#!/bin/bash
# Drive Talons under Xvfb, send arrow keys, probe responsiveness with Ctrl+Alt+X.
# Usage: talons_freeze.sh <binary-dir> <tag> <key> <repeats> [probe-key]
set -u
DIR=${1:?need binary dir}
TAG=${2:?need tag}
KEY=${3:-Down}
N=${4:-20}
PROBE=${5:-ctrl+alt+x}
OUT=/tmp/opencode/gui_${TAG}
mkdir -p "$OUT"
rm -f "$OUT"/*.png "$OUT/run.log" "$OUT/summary.txt"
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
cd "$DIR" || exit 1
: > "$OUT/summary.txt"

start_run() {
  "$DIR/aiwnios" >"$OUT/run.log" 2>&1 &
  P=$!
  pids=("$P")
  W=""
  for i in $(seq 1 120); do
    W=$(xdotool search --name AIWNIOS 2>/dev/null | tail -1)
    [ -n "$W" ] && break
    sleep 0.5
  done
  [ -n "$W" ] || { echo "NO WINDOW"; return 2; }
  for c in $(pgrep -P "$P" 2>/dev/null); do pids+=("$c"); done
  WP=$(xdotool getwindowpid "$W" 2>/dev/null || true)
  if [ -n "$WP" ]; then case " ${pids[*]} " in *" $WP "*) ;; *) pids+=("$WP");; esac; fi
  sleep 1
  xdotool windowactivate --sync "$W" 2>/dev/null || true
  xdotool type --window "$W" --delay 15 '#include "Demo/Games/Talons.HC"; '
  xdotool key --window "$W" Return
}
kill_run() {
  for p in "${pids[@]}"; do kill -TERM "$p" 2>/dev/null || true; done
  sleep 1
  for p in "${pids[@]}"; do kill -KILL "$p" 2>/dev/null || true; done
}
trap kill_run EXIT

ATTEMPT=0
while [ "$ATTEMPT" -lt 6 ]; do
  ATTEMPT=$((ATTEMPT+1))
  start_run
  OK=0
  for i in $(seq 1 25); do
    sleep 1
    import -window root "$OUT/start.png" 2>/dev/null
    SZ=$(stat -c %s "$OUT/start.png" 2>/dev/null || echo 0)
    if [ "$SZ" -gt 12000 ]; then OK=1; break; fi
    if grep -aqiE 'BadFree|Exception|Fault' "$OUT/run.log" 2>/dev/null; then break; fi
    if [ "$i" -eq 12 ]; then xdotool key --window "$W" Return; fi
  done
  echo "attempt=$ATTEMPT ok=$OK size=$SZ" >> "$OUT/summary.txt"
  if [ "$OK" -eq 1 ]; then break; fi
  kill_run
done
[ "$OK" -eq 1 ] || { echo "FAILED TO START" >> "$OUT/summary.txt"; cat "$OUT/summary.txt"; exit 3; }
cp "$OUT/start.png" "$OUT/before.png"
echo "window=$W pid=$P key=$KEY n=$N probe=$PROBE" >> "$OUT/summary.txt"
for i in $(seq 1 "$N"); do
  xdotool key --window "$W" "$KEY"
  if [ $((i % 10)) -eq 0 ]; then
    sleep 0.2
    import -window root "$OUT/k_${i}.png" 2>/dev/null
    echo "after ${i}x$KEY size=$(stat -c %s "$OUT/k_${i}.png" 2>/dev/null || echo 0)" >> "$OUT/summary.txt"
  fi
done
sleep 1
import -window root "$OUT/after.png" 2>/dev/null
echo "after=$(stat -c %s "$OUT/after.png" 2>/dev/null || echo 0)" >> "$OUT/summary.txt"
xdotool key --window "$W" $PROBE
for i in $(seq 1 8); do
  sleep 1
  import -window root "$OUT/x_${i}.png" 2>/dev/null
  echo "probe+${i}s size=$(stat -c %s "$OUT/x_${i}.png" 2>/dev/null || echo 0)" >> "$OUT/summary.txt"
done
echo '--- log errors ---' >> "$OUT/summary.txt"
grep -aiE 'error|verifier|unknown symbol|fault|assert|panic|exception|BadFree' "$OUT/run.log" | head -20 >> "$OUT/summary.txt" || true
cat "$OUT/summary.txt"
