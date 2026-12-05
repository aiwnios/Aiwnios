#!/bin/sh
# Fail-fast RUN-mode harness: boot the shipped HCRT in headless Chromium and
# screenshot it.  Optional third argument is a HolyC command line to execute
# (the page reads it from ?c=...; only used once run.html supports it).
#   wasm/run_gui.sh LOG PNG ['Ed("PersonalMenu.DD");']
set -u
cd "$(dirname "$0")/.." || exit 1
LOG=${1:-/tmp/opencode/run-gui.log}
PNG=${2:-/tmp/opencode/run-gui.png}
CMD=${3:-}
URL="http://127.0.0.1:8114/wasm/run.html"
if [ -n "$CMD" ]; then
  URL="$URL?c=$(python3 -c 'import sys,urllib.parse;print(urllib.parse.quote(sys.argv[1]))' "$CMD")"
fi
# The image bakes absolute addresses from the exact aiwnios.wasm that built
# it.  Running an image produced by an older build corrupts memory; refuse it.
if [ ! -f HCRT2.BIN ]; then
  echo "run_gui: HCRT2.BIN missing; run wasm/run_bootstrap.sh first"
  exit 1
fi
if [ aiwnios.wasm -nt HCRT2.BIN ]; then
  echo "run_gui: aiwnios.wasm is newer than HCRT2.BIN; regenerate the image" \
       "(wasm/run_bootstrap.sh) with this exact build"
  exit 1
fi
PROF=/tmp/opencode/chrome-run-gui
rm -rf "$PROF"
rm -f "$PNG"
# Fail fast: kill the browser as soon as a fatal JS/wasm error is logged.
FATAL='RuntimeError|RangeError|CompileError|SuspendError|AIWN main loop:|AIWN FATAL|Uncaught|aiwnJitCall: no function'
: > "$LOG"
DISPLAY=:99 timeout 300 wasm/browser.sh "$URL" "$PROF" "screenshot:$PNG" \
  > "$LOG" 2>&1 &
BPID=$!
deadline=$(( $(date +%s) + 120 ))
while :; do
  if grep -aqE "$FATAL" "$LOG"; then
    echo "verdict: RUN FAIL (early)"
    grep -am1 -A6 -E "$FATAL" "$LOG"
    kill $BPID 2>/dev/null
    exit 1
  fi
  kill -0 $BPID 2>/dev/null || break
  [ "$(date +%s)" -gt "$deadline" ] && break
  sleep 2
done
wait $BPID 2>/dev/null
rc=$?
echo "wall_rc=$rc png=$(stat -c%s "$PNG" 2>/dev/null || echo none)"
grep -aoE 'HCRT2\.BIN=[0-9]+[^"<]*' "$LOG" | head -1
if grep -aqE "$FATAL" "$LOG"; then
  echo "verdict: RUN FAIL"
  grep -am1 -A6 -E "$FATAL" "$LOG"
  exit 1
fi
echo "verdict: no trap (inspect $PNG)"
