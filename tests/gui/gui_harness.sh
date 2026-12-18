#!/bin/bash
# Headless GUI driver for aiwnios (reconstructed from AGENTS.md / DEVLOG.md).
#
# Usage:
#   gui_harness.sh <binary-dir> <include-line> <tag> [max-seconds]
#   gui_harness.sh <AiwniosGraphics.jar> <case-or-stock-include> <tag> [timeout]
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
# Use the common workload runner for the executable JAR. Unlike the native
# driver below, it owns its Xvfb and does not rely on a PNG file-size guess.
if [[ "$DIR" == *.jar ]]; then
  root=$(cd "$(dirname "$0")/../.." && pwd) || exit 1
  stock='^#include[[:space:]]+"(T:/)?Demo/Games/([[:alpha:]]+)\.HC";?$'
  if [[ "$LINE" =~ $stock ]]; then LINE=${BASH_REMATCH[2],,}; fi
  mkdir -p "$OUT" || exit 1
  out=$(mktemp -d "$OUT/jvm.XXXXXX") || exit 1
  echo "JVM GUI results: $out"
  exec python3 -B "$root/tests/workload/run.py" --jar "$DIR" --out "$out" \
    --case "$LINE" --timeout "${4:-90}"
fi

mkdir -p "$OUT"
rm -f "$OUT"/shot_*.png

unset WAYLAND_DISPLAY WAYLAND_SOCKET
if [[ "${AIWN_XVFB_READY:-0}" != "1" && "${DISPLAY:-}" != ":99" ]]; then
  if [[ -S /tmp/.X11-unix/X99 ]]; then
    export DISPLAY=:99
  elif command -v xvfb-run >/dev/null 2>&1 && command -v xauth >/dev/null 2>&1; then
    exec env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET \
      AIWN_XVFB_READY=1 SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy \
      xvfb-run -a -s "-screen 0 1280x1024x24" "$0" "$@"
  else
    export DISPLAY=:99
  fi
fi
export SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy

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
  import -window root "$PNG" 2>/dev/null
  SZ=$(stat -c %s "$PNG" 2>/dev/null || echo 0)
  echo "t=$((i*3))s size=$SZ" | tee -a "$OUT/summary.txt"
  if [ "$SZ" -gt "$BEST" ]; then BEST=$SZ; BESTPNG=$PNG; fi
  if [ "$SZ" -gt 8192 ] && [ "$i" -ge 2 ]; then break; fi
done

echo "best=$BEST png=$BESTPNG" | tee -a "$OUT/summary.txt"
echo "--- errors in run.log ---" | tee -a "$OUT/summary.txt"
grep -aE 'ERROR|error|Verifier|Unknown symbol|SIGSEGV|Fault' "$OUT/run.log" | head -30 | tee -a "$OUT/summary.txt" || true
