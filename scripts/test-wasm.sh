#!/usr/bin/env bash
# Run the headless Node.js regression suite for the WebAssembly runtime.
# Uses Bazel by default (pass --cmake to test build-wasm/site from CMake).
# Requires Node.js v24+ (no browser needed).
#
# Usage:
#   scripts/test-wasm.sh [--bazel|--cmake] [--dev|--release] [CASE_NAME ...]
#
# Examples:
#   scripts/test-wasm.sh                 # Run full acceptance suite via Bazel
#   scripts/test-wasm.sh --cmake         # Run full suite against CMake build-wasm/site
#   scripts/test-wasm.sh boot varoom     # Run specific cases only
#   scripts/test-wasm.sh workloads       # Exact RGB scenes + file/DolDoc/Sort
#   scripts/test-wasm.sh boot-stress     # 12 independent boots, no game or screenshots
#
# Environment:
#   AIWN_BUILD_SYSTEM Default build system: bazel (default) or cmake.
#   AIWN_WASM_SITE    Site directory override (default: bazel-bin/wasm_site or build-wasm/site).
#   AIWN_TEST_OUT     Output directory (default: /tmp/aiwn-node-test).
#   AIWN_BOOT_TRIALS  Number of boot-stress trials (default: 12).
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck source=scripts/_bazel_common.sh
source "$ROOT/scripts/_bazel_common.sh"

BUILD_SYSTEM=${AIWN_BUILD_SYSTEM:-bazel}
WASM_PROFILE="wasm-release"
CASES=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --bazel) BUILD_SYSTEM=bazel; shift ;;
    --cmake) BUILD_SYSTEM=cmake; shift ;;
    --dev) WASM_PROFILE="wasm-dev"; shift ;;
    --release) WASM_PROFILE="wasm-release"; shift ;;
    -h|--help)
      sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *)
      CASES+=("$1"); shift ;;
  esac
done

BUILD_SYSTEM=$(aiwn_norm_build_system "$BUILD_SYSTEM")
OUT=${AIWN_TEST_OUT:-/tmp/aiwn-node-test}

if [[ -n "${AIWN_WASM_SITE:-}" ]]; then
  SITE="$AIWN_WASM_SITE"
elif [[ "$BUILD_SYSTEM" == "bazel" ]]; then
  SITE="$ROOT/bazel-bin/wasm_site"
  if [[ ! -f "$SITE/aiwnios.wasm" ]]; then
    "$ROOT/scripts/build-wasm.sh" --bazel "--${WASM_PROFILE#wasm-}"
  fi
else
  SITE="$ROOT/build-wasm/site"
fi

if [[ ! -f "$SITE/aiwnios.wasm" ]]; then
  echo "Missing $SITE/aiwnios.wasm — run scripts/build-wasm.sh first." >&2
  exit 1
fi

DEFAULT_CASES=(
  boot ed_personal man_uf uf_uf callerrep isfile-debug depth-lines
  ctrl_alt_c ctrl_alt_x ctrl_m
  talons varoom zrun mp_threads aiwnios_help xcaliber after_egypt
)
RUN_ALL=0
if [[ ${#CASES[@]} -eq 0 ]]; then
  CASES=("${DEFAULT_CASES[@]}")
  RUN_ALL=1
fi

mkdir -p "$OUT"
run_one() {
  local name=$1
  shift
  printf '=== %s ===\n' "$name"
  node "$ROOT/wasm/node_harness.js" --site "$SITE" "$@" --png "$OUT/$name.png" --text "$OUT/$name.txt"
}

for c in "${CASES[@]}"; do
  case "$c" in
    workloads)
      workload_out=$(mktemp -d "$OUT/workloads.XXXXXX")
      printf 'Workload results: %s\n' "$workload_out"
      python3 -B "$ROOT/tests/workload/run_wasm.py" --site "$SITE" --out "$workload_out"
      ;;
    tinkwanios)
      fixtures="$ROOT/tests/compat/tinkwanios"
      run_one tinkwanios --mount "$fixtures/Bitfield.HC:/Bitfield.HC" \
        --mount "$fixtures/FirstSize.HC:/FirstSize.HC" \
        --cmd '#include "/Bitfield.HC"; #include "/FirstSize.HC"; if (bf_pass==65 && !bf_fail && b.age==0 && backup[2].age==2 && !StrCmp(backup[1].name,"Grace Hopper")) FileWrite("/TinkResult","PASS",4);' \
        --expect-file '/TinkResult:PASS' --wait 6 --timeout 30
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
    depth-lines)
      run_one depth-lines --mount "$ROOT/tests/workload/depth_lines.HC:/DepthLineCheck.HC" \
        --cmd '#include "/DepthLineCheck.HC";' --cores 1 --finish-file /DepthLineCheck \
        --expect-file /DepthLineCheck:PASS --timeout 20
      ;;
    isfile-debug)
      run_one isfile-debug --mount "$ROOT/Src/DskDirB.HC:/IsFileProbe" \
        --cmd 'if (IsFile("/IsFileProbe") && !IsFile("/MissingIsFileProbe")) FileWrite("/IsFileResult","PASS",4); Uf("IsFile");' \
        --expect-file '/IsFileResult:PASS' --wait 4 --timeout 20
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
      echo "Valid cases: workloads jit-dispatch boot-stress boot ed_personal man_uf uf_uf callerrep isfile-debug depth-lines ctrl_alt_c ctrl_alt_x ctrl_m talons varoom zrun mp_threads aiwnios_help xcaliber after_egypt" >&2
      exit 1
      ;;
  esac
done
if ((RUN_ALL)); then
  printf 'ALL NODE TESTS PASSED (artifacts in %s)\n' "$OUT"
else
  printf 'SELECTED NODE TESTS PASSED (artifacts in %s)\n' "$OUT"
fi
