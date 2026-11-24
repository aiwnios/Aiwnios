#!/bin/bash
# Headless GUI driver for aiwnios (reconstructed from AGENTS.md / DEVLOG.md).
#
# Usage:
#   gui_harness.sh <binary-dir> <include-line> <tag> [max-seconds]
#
# Example:
#   gui_harness.sh /home/user/AIWN '#include "Community/blazeitfgt/zRun.HC";' mine 60
#
# Launches <binary-dir>/aiwnios under Xvfb :99, types the include line into the
# live GUI command line, screenshots the root window every 3 s, and stops early
# when a rendered frame (>8 KiB) appears.  Logs/screenshots go to
# /tmp/opencode/gui_<tag>/.  A blank frame is ~295 bytes; a drawn one is 4-15 KiB.
set -u

DIR=${1:?need binary dir}
LINE=${2:?need HolyC include line}
TAG=${3:-gui}
MAXSEC=${4:-60}
OUT=/tmp/opencode/gui_${TAG}
mkdir -p "$OUT"
rm -f "$OUT"/shot_*.png

export DISPLAY=:99 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy

pids=()
cleanup() {
  for p in "${pids[@]}"; do kill -TERM "$p" 2>/dev/null || true; done
  sleep 1
  for p in "${pids[@]}"; do kill -KILL "$p" 2>/dev/null || true; done
}
trap cleanup EXIT

cd "$DIR" || exit 1
"$DIR/aiwnios" >"$OUT/run.log" 2>&1 &
PID=$!
pids+=("$PID")

W=""
for i in $(seq 1 120); do
  W=$(xdotool search --name AIWNIOS 2>/dev/null | tail -1)
  [ -n "$W" ] && break
  sleep 0.5
done
if [ -z "$W" ]; then
  echo "ERROR: no AIWNIOS window appeared (see $OUT/run.log)" | tee "$OUT/summary.txt"
  exit 2
fi
echo "window=$W pid=$PID" | tee "$OUT/summary.txt"

# The worker is forked; record it so cleanup kills the whole tree.
for c in $(pgrep -P "$PID" 2>/dev/null); do pids+=("$c"); done
WPID=$(xdotool getwindowpid "$W" 2>/dev/null || echo "")
if [ -n "$WPID" ]; then
  case " ${pids[*]} " in *" $WPID "*) ;; *) pids+=("$WPID");; esac
fi

sleep 1
xdotool windowactivate --sync "$W" 2>/dev/null || true
xdotool type --window "$W" --delay 15 "$LINE"
xdotool key --window "$W" Return
echo "typed: $LINE" | tee -a "$OUT/summary.txt"

BEST=0
BESTPNG=""
for i in $(seq 1 $((MAXSEC / 3))); do
  sleep 3
  PNG="$OUT/shot_$(printf '%02d' "$i").png"
  DISPLAY=:99 import -window root "$PNG" 2>/dev/null
  SZ=$(stat -c %s "$PNG" 2>/dev/null || echo 0)
  echo "t=$((i*3))s size=$SZ" | tee -a "$OUT/summary.txt"
  if [ "$SZ" -gt "$BEST" ]; then BEST=$SZ; BESTPNG=$PNG; fi
  if [ "$SZ" -gt 8192 ] && [ "$i" -ge 2 ]; then break; fi
done

echo "best=$BEST png=$BESTPNG" | tee -a "$OUT/summary.txt"
echo "--- errors in run.log ---" | tee -a "$OUT/summary.txt"
grep -aE 'ERROR|error|Verifier|cranelift backend|Unknown symbol|SIGSEGV|Fault' "$OUT/run.log" | head -30 | tee -a "$OUT/summary.txt" || true
