#!/bin/sh
# Headless browser driver used by all WASM evidence runs.
#   DISPLAY=:99 ONLY -- DISPLAY=:0 is WSLg and would pop windows on the desktop.
# Usage: wasm/browser.sh URL PROFILE [dump-dom|screenshot:file.png]
set -eu
URL=$1
PROFILE=$2
ACTION=${3:-dump-dom}
DISPLAY=:99 exec chromium --headless=new --no-sandbox --disable-dev-shm-usage --mute-audio \
  --use-gl=swiftshader --user-data-dir="$PROFILE" \
  --window-size=1280,1024 --virtual-time-budget=15000 \
  --enable-logging=stderr --log-level=0 \
  --js-flags="--max-old-space-size=4096" \
  $(case "$ACTION" in dump-dom) echo --dump-dom ;; screenshot:*) echo "--screenshot=${ACTION#screenshot:}" ;; esac) \
  "$URL"
