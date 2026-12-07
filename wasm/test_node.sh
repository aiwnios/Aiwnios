#!/bin/sh
# Fast headless Node.js regression suite for the Aiwnios WebAssembly runtime.
# Runs all Part 1 acceptance checks directly in Node v26+ with zero browser.
set -eu
src=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
site="${1:-$src/build-wasm/site}"
out="${2:-/tmp/aiwn-node-test}"
mkdir -p "$out"

run_case() {
  name=$1
  shift
  printf '=== %s ===\n' "$name"
  node "$src/wasm/node_harness.js" --site "$site" "$@" --png "$out/$name.png" --text "$out/$name.txt"
}

run_case boot --wait 4 --min-frames 2
run_case ed_personal --cmd 'Ed("PersonalMenu.DD");' --wait 4
run_case man_uf --cmd 'Man("Uf");' --wait 4
run_case uf_uf --cmd 'Uf("Uf");' --wait 3
run_case callerrep --cmd 'CallerRep;' --wait 3
run_case ctrl_alt_c --cmd 'while(1);' --keys Control+Alt+c --key-delay 1.5 --wait 2
run_case ctrl_alt_x --cmd 'while(1);' --keys Control+Alt+x --key-delay 1.5 --wait 2
run_case ctrl_m --keys Control+m --key-delay 2.0 --wait 3
run_case talons --cmd 'Sleep(2500); #include "Demo/Games/Talons.HC";' --wait 11 --timeout 25
run_case varoom --cmd 'Sleep(2500); #include "Demo/Games/Varoom.HC";' --wait 7 --timeout 20
run_case zrun --cmd 'Sleep(2500); #include "Community/blazeitfgt/zRun.HC";' --keys Space --keys Space --key-delay 6.5 --wait 3 --timeout 25
run_case mp_threads --mount "$src/tests/t/t_mp_threads.HC:/t_mp_threads.HC" --cmd '#include "/t_mp_threads.HC";' --expect-file '/mp_test_result.txt:MP_THREADS_PASS' --wait 5 --timeout 25
run_case aiwnios_help --cmd 'if (FileFind("AiwniosHelp/Main.DD") && FileFind("HSNotes.DD") && FileFind("DolNet/run.HC")) FileWrite("/help_ok.txt", "HELP_PASS\n", 10); Ed("AiwniosHelp/Main.DD");' --expect-file '/help_ok.txt:HELP_PASS' --wait 4 --timeout 20
run_case xcaliber --cmd 'Sleep(1500); Cd("Apps/X-Caliber");; #include "Run.HC";' --wait 9 --timeout 25 --min-frames 10
run_case after_egypt --cmd 'Sleep(1500); Cd("AfterEgypt");; #include "Run.HC";' --wait 9 --timeout 25 --min-frames 10

printf 'ALL NODE TESTS PASSED (PNGs in %s)\n' "$out"
