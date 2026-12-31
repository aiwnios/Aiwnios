#!/usr/bin/env bash
# Build the CURRENT tree for RV64, bootstrap twice, then exercise JIT/AOT.
# Usage: scripts/test-riscv64.sh [--backend AIR] [--build-dir DIR] [--talons] [--workloads]
# Env: SDL2_DIR, QEMU_LD_PREFIX, RV64_GUEST_LIBS, AIWN_BUILD_JOBS.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
build=""
backend=AIR
talons=0
workloads=0
while (($#)); do
  case "$1" in
    --backend) backend="${2:?--backend requires AIR}"; shift 2 ;;
    --build-dir) build="${2:?--build-dir requires a directory}"; shift 2 ;;
    --talons) talons=1; shift ;;
    --workloads) workloads=1; shift ;;
    -h|--help) sed -n '2,4p' "$0"; exit ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
done
backend=${backend^^}
[[ "$backend" == AIR ]] || { echo "Invalid backend: $backend (expected AIR)" >&2; exit 2; }
build=${build:-"$root/build-riscv64-${backend,,}"}
mkdir -p "$build"
build=$(cd "$build" && pwd)
[[ "$build" != "$root" ]] || { echo "Use a separate build directory" >&2; exit 2; }
runner=(qemu-riscv64)
if [[ -z "${QEMU_CPU:-}" ]]; then
  if qemu-riscv64 -cpu help 2>&1 | grep -q 'rva23u64'; then
    runner+=(-cpu rva23u64)
  else
    runner+=(-cpu max)
  fi
fi
[[ ! ${QEMU_LD_PREFIX:-} ]] || runner+=(-L "$QEMU_LD_PREFIX")
[[ ! ${RV64_GUEST_LIBS:-} ]] || runner+=(-E "LD_LIBRARY_PATH=$RV64_GUEST_LIBS")
if [[ -n "${AIWN_PREBUILT_BIN:-}" ]]; then
  cp -L "$AIWN_PREBUILT_BIN" "$build/aiwnios"
  chmod +x "$build/aiwnios"
else
  extra=()
  [[ ! ${SDL2_DIR:-} ]] || extra+=("-DSDL2_DIR=$SDL2_DIR")
  [[ ! ${AIWN_LTO:-} ]] || extra+=("-DAIWN_LTO=$AIWN_LTO")
  [[ ! ${AIWN_CLANG:-} ]] || extra+=("-DAIWN_CLANG=$AIWN_CLANG")
  cmake -S "$root" -B "$build" \
    -DCMAKE_TOOLCHAIN_FILE="$root/cmake/toolchains/riscv64-linux-gnu.cmake" \
    -DAIWN_BACKEND="$backend" -DAIWN_SKIP_BOOTSTRAP=ON \
    -DAIWN_RUNTIME_OUTPUT_DIRECTORY="$build" "${extra[@]}"
  cmake --build "$build" --target aiwnios --parallel "${AIWN_BUILD_JOBS:-4}"
fi
stage=$(mktemp -d "$build/rv64-test.XXXXXX")
echo "RV64 results: $stage"
ln -s "$root/Src" "$root/God" "$root/Doc" "$root/Demo" "$stage/"
cp "$root/tests/rv64/"*.HC "$root/tests/t/t_mp_threads.HC" "$root/tests/t/t_bounds_check.HC" "$root/tests/type_storage_matrix.HC" "$stage/"
printf '#include "t_mp_threads.HC";\nExitAiwnios;\n' > "$stage/mp.HC"
printf '#include "Demo/StkGrow.HC";\nExitAiwnios;\n' > "$stage/stkgrow.HC"
run() {
  local name=$1 seconds=$2
  shift 2
  if ! (cd "$stage" && timeout "$seconds" "${runner[@]}" "$build/aiwnios" "$@") > "$stage/$name.log" 2>&1; then
    tail -c 8192 "$stage/$name.log" >&2
    return 1
  fi
}
require() {
  local name=$1 marker=$2
  if ! grep -aE -- "$marker" "$stage/$name.log"; then
    echo "$name: missing $marker" >&2
    tail -c 8192 "$stage/$name.log" >&2
    return 1
  fi
}
for i in 1 2; do
  run "bootstrap-$i" 240 -db
  require "bootstrap-$i" '^Errs:0 '
done
run abi 45 -dFc -t . abi.HC
run args 45 -dFc -t . args.HC
for marker in '^RV_INTEGER:285$' '^RV_FLOAT:287\.25$' '^RV_FCONST:9\.25$' '^RV_FSTACK:153\.25$' '^RV_ASM:77$'; do require abi "$marker"; done
! grep -aq 'ERROR: Undefined Extern' "$stage/abi.log" || { cat "$stage/abi.log" >&2; exit 1; }
for marker in '^RV_ARGS:3:\[mix 7 2\.5 ok\]$' '^RV_ARGS:0:\[empty\]$'; do require args "$marker"; done
run aot 60 -dFc -t . load.HC
for marker in '^RV_AOT_LOCAL:88$' '^RV_AOT_IMPORT:77$' '^RV_AOT_GLOBAL_OK$' '^RV_AOT_ADDENDS:13:first,29:second$' '^RV_AOT_RETURNED$'; do
  require aot "$marker"
done
! grep -aq 'Unresolved Reference:' "$stage/aot.log" || { cat "$stage/aot.log" >&2; exit 1; }
if [[ ${AIWN_BLOCK_STRICT:-0} == 1 ]]; then
  cp "$root/tests/backend/test_risc64_block.HC" "$stage/"
  run block 45 -dFc -t . test_risc64_block.HC
  require block '^RISC_BLOCK failures=0$'
fi
run atomic 45 -dFc -t . atomic.HC
require atomic '^RV_NARROW:41,0,43,91,15,1200$'
run memset 45 -dFc -t . memset.HC
require memset '^RV_MEMSET_PASS$'
run mp 60 -dFc -t . mp.HC
require mp '^MP_THREADS_PASS'
run bounds 60 -a -dFc -t . t_bounds_check.HC
for marker in '^CLEAN_OK:5,12345678$' 'AIWN BOUNDS: heap-buffer-overflow.*width=1.*shadow=0x05' 'AIWN BOUNDS: heap-buffer-overflow.*width=4, bad_off=\+2' 'AIWN BOUNDS: heap-use-after-free.*shadow=0xfd' '^BOUNDS_TEST_DONE$'; do
  require bounds "$marker"
done
run stkgrow 45 -dFc -t . stkgrow.HC
require stkgrow '^StkGrow\(1000000\) = 500000500000$'
for lvl in none speed speed_and_size; do
  AIWN_BLOCK_STRICT=1 run "type-matrix-$lvl" 60 --jit-opt-level "$lvl" -dFc -t . type_storage_matrix.HC
  require "type-matrix-$lvl" '^TYPE_STORAGE_MATRIX checks=[1-9][0-9]* failures=0$'
done
python3 -B "$root/tests/check_dbg_info.py" \
  --dbg "$stage/HCRT2.DBG.Z" --bin "$stage/HCRT2.BIN" \
  --exe "$build/aiwnios" --root "$root" --timeout 90 \
  --runner "${runner[@]}"
run_talons_qemu() {
  local -a video_args=(--video dummy)
  local -a env_prefix=(env -u DISPLAY -u WAYLAND_DISPLAY -u WAYLAND_SOCKET SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy)
  if [[ "${AIWN_HEADED:-0}" == "1" && -n "${DISPLAY:-}" ]]; then
    video_args=(--video x11)
    env_prefix=(env SDL_VIDEODRIVER=x11 SDL_AUDIODRIVER=dummy)
  fi
  local max_attempts=3 attempt=1
  local -a expected_cases=(roll pitch banked)
  local -a case_args=()
  while ((attempt <= max_attempts)); do
    local out_dir="$stage/talons"
    if ((attempt > 1)); then
      out_dir="$stage/talons-retry-$((attempt - 1))"
    fi
    local run_rc=0
    "${env_prefix[@]}" python3 -B "$root/tests/gui/talons_headless.py" \
         --boot "$stage" --out "$out_dir" --start-timeout 60 --timeout 15 \
         "${video_args[@]}" ${case_args[@]+"${case_args[@]}"} -- "${runner[@]}" "$build/aiwnios" || run_rc=$?
    # Fail closed unless results.jsonl contains the exact complete expected_cases set.
    # Only retry if EVERY failed trial crashed strictly due to QEMU's own internal
    # host TCG SIGSEGV ("qemu-riscv64: QEMU internal SIGSEGV"); never mask guest bugs.
    local retry_list=""
    if ! retry_list=$(python3 - "$out_dir" "$run_rc" "${expected_cases[@]}" <<'PY'
import json, pathlib, sys
out_dir = pathlib.Path(sys.argv[1])
run_rc = int(sys.argv[2])
expected_cases = sys.argv[3:]
res_file = out_dir / "results.jsonl"
if not res_file.exists() or not expected_cases:
    sys.exit(1)
try:
    rows = [json.loads(line) for line in res_file.read_text().splitlines() if line.strip()]
except json.JSONDecodeError:
    sys.exit(1)
seen_cases = [r.get("case") for r in rows]
if sorted(seen_cases) != sorted(expected_cases):
    sys.exit(1)
failed = [(i + 1, r) for i, r in enumerate(rows) if r.get("result") != r.get("expected")]
if not failed:
    sys.exit(0 if run_rc == 0 else 1)
if run_rc == 0:
    sys.exit(1)
cases = []
for idx, r in failed:
    if r.get("result") != "process-failed" or r.get("exit_code") != -11:
        sys.exit(1)
    run_log = out_dir / f"{idx:02d}-{r['case']}" / "run.log"
    if not run_log.exists():
        sys.exit(1)
    if "qemu-riscv64: QEMU internal SIGSEGV" not in run_log.read_text(errors="replace"):
        sys.exit(1)
    if r["case"] not in cases:
        cases.append(r["case"])
print("\n".join(cases))
PY
    ); then
      return 1
    fi
    if [[ -z "$retry_list" ]]; then
      return 0
    fi
    if ((attempt == max_attempts)); then
      echo "RV64 Talons hit QEMU internal SIGSEGV on all $max_attempts attempts" >&2
      return 1
    fi
    echo "Warning: retrying RV64 Talons after QEMU internal SIGSEGV (attempt $attempt/$max_attempts): $retry_list" >&2
    expected_cases=()
    case_args=()
    while IFS= read -r c; do
      if [[ -n "$c" ]]; then
        expected_cases+=("$c")
        case_args+=(--case "$c")
      fi
    done <<< "$retry_list"
    attempt=$((attempt + 1))
  done
}
if ((talons)); then
  run_talons_qemu
fi
if ((workloads)); then
  python3 -B "$root/tests/workload/run.py" --boot "$stage" --out "$stage/workloads" \
    --timeout 60 -- "${runner[@]}" "$build/aiwnios"
fi
echo "RV64 $backend TESTS PASSED"
