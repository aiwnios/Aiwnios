#!/bin/bash
# Drive Talons with configurable (humanlike) key intervals and probe responsiveness.
# Usage: talons_keys.sh <binary-dir> <include-line> <tag> <key> <count> <delay-ms> [probe]
set -u
DIR=${1:?need binary dir}
LINE=${2:?need include line}
TAG=${3:?need tag}
KEY=${4:-Up}
N=${5:-20}
DELAY=${6:-80}
PROBE=${7:-ctrl+alt+x}
OUT=/home/user/aiwn-work/gui_${TAG}
mkdir -p "$OUT"
rm -f "$OUT"/*.png "$OUT"/run.log "$OUT"/summary.txt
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

pids=()
cleanup() {
  for p in "${pids[@]}"; do kill -TERM "$p" 2>/dev/null || true; done
  sleep 1
  for p in "${pids[@]}"; do kill -KILL "$p" 2>/dev/null || true; done
}
trap cleanup EXIT

attempt=0; ok=0
while [ "$attempt" -lt 6 ]; do
  attempt=$((attempt+1))
  "$DIR/aiwnios" >"$OUT/run.log" 2>&1 &
  P=$!
  pids=("$P")
  W=""
  for i in $(seq 1 120); do
    W=$(xdotool search --name AIWNIOS 2>/dev/null | tail -1)
    [ -n "$W" ] && break
    sleep 0.5
  done
  [ -n "$W" ] || { echo "NO WINDOW" >> "$OUT/summary.txt"; continue; }
  for c in $(pgrep -P "$P" 2>/dev/null); do pids+=("$c"); done
  WP=$(xdotool getwindowpid "$W" 2>/dev/null || true)
  if [ -n "$WP" ]; then case " ${pids[*]} " in *" $WP "*) ;; *) pids+=("$WP");; esac; fi
  sleep 1
  xdotool windowactivate --sync "$W" 2>/dev/null || true
  xdotool type --window "$W" --delay 15 "$LINE"
  xdotool key --window "$W" Return
  ok=0; SZ=0
  for i in $(seq 1 25); do
    sleep 1
    import -window root "$OUT/start.png" 2>/dev/null
    SZ=$(stat -c %s "$OUT/start.png" 2>/dev/null || echo 0)
    [ "$SZ" -gt 12000 ] && { ok=1; break; }
  done
  echo "attempt=$attempt ok=$ok size=$SZ" >> "$OUT/summary.txt"
  [ "$ok" -eq 1 ] && break
  cleanup
done
[ "$ok" -eq 1 ] || { cat "$OUT/summary.txt"; exit 3; }
cp "$OUT/start.png" "$OUT/before.png"
echo "window=$W pid=$P key=$KEY n=$N delay=$DELAY probe=$PROBE" >> "$OUT/summary.txt"

for i in $(seq 1 "$N"); do
  xdotool key --window "$W" "$KEY"
  sleep "$(awk "BEGIN{printf \"%.3f\",$DELAY/1000}")"
  if [ $((i % 10)) -eq 0 ]; then
    import -window root "$OUT/k_${i}.png" 2>/dev/null
    echo "after ${i}x$KEY size=$(stat -c %s "$OUT/k_${i}.png" 2>/dev/null || echo 0)" >> "$OUT/summary.txt"
  fi
done
sleep 1
import -window root "$OUT/after.png" 2>/dev/null
echo "after=$(stat -c %s "$OUT/after.png" 2>/dev/null || echo 0)" >> "$OUT/summary.txt"
# Freeze check: two frames 2 s apart, no input in between.
sleep 2
import -window root "$OUT/check1.png" 2>/dev/null
sleep 2
import -window root "$OUT/check2.png" 2>/dev/null
if cmp -s "$OUT/check1.png" "$OUT/check2.png"; then
  echo "FREEZECHECK=FROZEN" >> "$OUT/summary.txt"
else
  echo "FREEZECHECK=ALIVE" >> "$OUT/summary.txt"
fi
xdotool key --window "$W" $PROBE
for i in $(seq 1 8); do
  sleep 1
  import -window root "$OUT/x_${i}.png" 2>/dev/null
  echo "probe+${i}s size=$(stat -c %s "$OUT/x_${i}.png" 2>/dev/null || echo 0)" >> "$OUT/summary.txt"
done
echo '--- log errors ---' >> "$OUT/summary.txt"
grep -aiE 'error|verifier|unknown symbol|fault|assert|panic|exception|BadFree' "$OUT/run.log" | head -20 >> "$OUT/summary.txt" || true
cat "$OUT/summary.txt"
