#!/usr/bin/env bash
# Run the headless Node.js regression suite for the WebAssembly runtime.
# Requires Node.js v24+ (no browser needed).
#
# Usage:
#   scripts/test-wasm.sh [CASE_NAME ...]
#
# Examples:
#   scripts/test-wasm.sh                 # Run all 11 acceptance tests
#   scripts/test-wasm.sh boot varoom     # Run specific cases only
#
# Environment:
#   AIWN_WASM_SITE   Site directory (default: build-wasm/site)
#   AIWN_TEST_OUT    Output directory for PNG screenshots (default: /tmp/aiwn-node-test)
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SITE=${AIWN_WASM_SITE:-$ROOT/build-wasm/site}
OUT=${AIWN_TEST_OUT:-/tmp/aiwn-node-test}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
  exit 0
fi

if [[ ! -f "$SITE/aiwnios.wasm" ]]; then
  echo "Missing $SITE/aiwnios.wasm — run scripts/build-wasm.sh first." >&2
  exit 1
fi

if [[ $# -eq 0 ]]; then
  exec "$ROOT/wasm/test_node.sh" "$SITE" "$OUT"
fi

mkdir -p "$OUT"
run_one() {
  local name=$1
  shift
  printf '=== %s ===\n' "$name"
  node "$ROOT/wasm/node_harness.js" --site "$SITE" "$@" --png "$OUT/$name.png"
}

for c in "$@"; do
  case "$c" in
    boot)        run_one boot --wait 4 ;;
    ed_personal) run_one ed_personal --cmd 'Ed("PersonalMenu.DD");' --wait 4 ;;
    man_uf)      run_one man_uf --cmd 'Man("Uf");' --wait 4 ;;
    uf_uf)       run_one uf_uf --cmd 'Uf("Uf");' --wait 3 ;;
    callerrep)   run_one callerrep --cmd 'CallerRep;' --wait 3 ;;
    ctrl_alt_c)  run_one ctrl_alt_c --cmd 'while(1);' --keys Control+Alt+c --key-delay 1.5 --wait 2 ;;
    ctrl_alt_x)  run_one ctrl_alt_x --cmd 'while(1);' --keys Control+Alt+x --key-delay 1.5 --wait 2 ;;
    ctrl_m)      run_one ctrl_m --keys Control+m --key-delay 2.0 --wait 3 ;;
    talons)      run_one talons --cmd 'Sleep(2500); #include "Demo/Games/Talons.HC";' --wait 11 --timeout 25 ;;
    varoom)      run_one varoom --cmd 'Sleep(2500); #include "Demo/Games/Varoom.HC";' --wait 7 --timeout 20 ;;
    zrun)        run_one zrun --cmd 'Sleep(2500); #include "Community/blazeitfgt/zRun.HC";' --keys Space --keys Space --key-delay 6.5 --wait 3 --timeout 25 ;;
    mp_threads)  run_one mp_threads --mount "$ROOT/tests/t/t_mp_threads.HC:/t_mp_threads.HC" --cmd '#include "/t_mp_threads.HC";' --expect-file '/mp_test_result.txt:MP_THREADS_PASS' --wait 5 --timeout 25 ;;
    *)
      echo "Unknown test case: $c" >&2
      echo "Valid cases: boot ed_personal man_uf uf_uf callerrep ctrl_alt_c ctrl_alt_x ctrl_m talons varoom zrun mp_threads" >&2
      exit 1
      ;;
  esac
done
printf 'SELECTED NODE TESTS PASSED (PNGs in %s)\n' "$OUT"
