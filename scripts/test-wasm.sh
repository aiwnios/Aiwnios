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
#   scripts/test-wasm.sh workloads      # Exact RGB scenes + file/DolDoc/Sort
#   scripts/test-wasm.sh boot-stress    # 12 independent boots, no game or screenshots
#
# Environment:
#   AIWN_WASM_SITE   Site directory (default: build-wasm/site)
#   AIWN_TEST_OUT    Output directory (default: /tmp/aiwn-node-test)
#   AIWN_BOOT_TRIALS Number of boot-stress trials (default: 12)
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
  node "$ROOT/wasm/node_harness.js" --site "$SITE" "$@" --png "$OUT/$name.png" --text "$OUT/$name.txt"
}

for c in "$@"; do
  case "$c" in
    workloads)
      workload_out=$(mktemp -d "$OUT/workloads.XXXXXX")
      printf 'Workload results: %s\n' "$workload_out"
      python3 -B "$ROOT/tests/workload/run_wasm.py" --site "$SITE" --out "$workload_out"
      ;;
    jit-dispatch)
      run_one jit-dispatch --mount "$ROOT/tests/workload/jit_dispatch.HC:/jit_dispatch.HC" \
        --cmd '#include "/jit_dispatch.HC";' --expect-file '/JitDispatchResult:PASS' --wait 4 --timeout 20
      ;;
    boot-stress)
      trials=${AIWN_BOOT_TRIALS:-12}
      if [[ ! "$trials" =~ ^[1-9][0-9]*$ ]]; then
        echo 'AIWN_BOOT_TRIALS must be a positive integer' >&2
        exit 2
      fi
      logs=$(mktemp -d "$OUT/boot-stress.XXXXXX")
      for ((i=1; i<=trials; ++i)); do
        if ! timeout 25s node "$ROOT/wasm/node_harness.js" --site "$SITE" --wait 4 \
            --min-frames 2 --timeout 20 > "$logs/boot-$i.log" 2>&1; then
          echo "Cold boot $i/$trials failed: $logs/boot-$i.log" >&2
          cat "$logs/boot-$i.log" >&2
          exit 1
        fi
      done
      printf '%s cold boots passed: %s\n' "$trials" "$logs"
      ;;
    boot)        run_one boot --wait 4 --min-frames 2 ;;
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
    aiwnios_help) run_one aiwnios_help --cmd 'if (FileFind("AiwniosHelp/Main.DD") && FileFind("HSNotes.DD") && FileFind("DolNet/run.HC")) FileWrite("/help_ok.txt", "HELP_PASS\n", 10); Ed("AiwniosHelp/Main.DD");' --expect-file '/help_ok.txt:HELP_PASS' --wait 4 --timeout 20 ;;
    xcaliber)    run_one xcaliber --cmd 'Sleep(1500); Cd("Apps/X-Caliber");; #include "Run.HC";' --wait 9 --timeout 25 --min-frames 10 ;;
    after_egypt) run_one after_egypt --cmd 'Sleep(1500); Cd("AfterEgypt");; #include "Run.HC";' --wait 9 --timeout 25 --min-frames 10 ;;
    *)
      echo "Unknown test case: $c" >&2
      echo "Valid cases: workloads jit-dispatch boot-stress boot ed_personal man_uf uf_uf callerrep ctrl_alt_c ctrl_alt_x ctrl_m talons varoom zrun mp_threads aiwnios_help xcaliber after_egypt" >&2
      exit 1
      ;;
  esac
done
printf 'SELECTED NODE TESTS PASSED (artifacts in %s)\n' "$OUT"
