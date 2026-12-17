#!/bin/bash
# Run stock TempleOS games on the JVM desktop under the headless Xvfb driver.
#
# Usage:
#   jvm_games.sh <AiwniosGraphics.jar> <jdk-home> [checkout] [mode...]
#
# Modes are GraphicsShellWindowOracle drivers: talons (default), varoom.
# The native gui harness lives in scripts/ci-local.sh; this is its JVM peer.
set -euo pipefail

JAR=$(readlink -f "${1:?need AiwniosGraphics.jar}")
JDK=$(readlink -f "${2:?need jdk home}")
if [ $# -ge 3 ]; then
  ROOT=$(readlink -f "$3")
  shift 3
else
  ROOT=$(readlink -f "$(dirname "$0")/../../..")
  shift 2
fi
MODES=("$@")
[ ${#MODES[@]} -eq 0 ] && MODES=(talons varoom)

WORK=$(mktemp -d)
trap 'rm -rf -- "$WORK"' EXIT

"$JDK/bin/javac" --release 24 -cp "$JAR" -d "$WORK" \
  "$ROOT/ports/jvm/tests/GraphicsShellWindowOracle.java" \
  "$ROOT/ports/jvm/tests/GuestRegistryOracle.java"
CP="$WORK:$JAR"

SHOTS=${JVM_GUI_SHOTS:-${TMPDIR:-/tmp}/aiwn-jvm-gui}
mkdir -p "$SHOTS"
for mode in "${MODES[@]}"; do
  echo "================ jvm-gui $mode ================"
  # A guest that stops yielding must not wedge the harness forever.
  timeout --signal=TERM --kill-after=10 "${JVM_GAME_TIMEOUT:-240}" \
    xvfb-run -n 99 -a -s "-screen 0 1280x1024x24 -extension GLX -nolisten tcp -noreset" \
      env PATH= "$JDK/bin/java" --illegal-native-access=deny -Xverify:all \
        -cp "$CP" GraphicsShellWindowOracle "--$mode" "$SHOTS/jvm-gui-$mode"
done
