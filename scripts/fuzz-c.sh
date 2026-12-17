#!/usr/bin/env bash
# Build and run libFuzzer + ASan/UBSan (or TSan) targets covering c/ via Bazel.
#
# Usage:
#   ./scripts/fuzz-c.sh [--tsan] [--jobs N] [SECONDS_PER_TARGET] [TARGET ...]
#
# Examples:
#   ./scripts/fuzz-c.sh                           # 5s per target across all 10 targets
#   ./scripts/fuzz-c.sh --jobs 4 30               # 30s x 10 targets (~5 min) across 4 cores
#   ./scripts/fuzz-c.sh --tsan 10 fuzz_mem_mt fuzz_cque_mt fuzz_fs_vfs
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
# shellcheck source=scripts/_bazel_common.sh
source "$ROOT/scripts/_bazel_common.sh"

CONFIG="fuzz"
JOBS="1"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --tsan) CONFIG="fuzz-tsan"; shift ;;
    --jobs|-j) JOBS="${2:?--jobs requires a number}"; shift 2 ;;
    *) break ;;
  esac
done

SECS="${1:-5}"
if [[ $# -gt 0 ]]; then shift; fi

ALL_TARGETS=(
  fuzz_lzw
  fuzz_wasm_disasm
  fuzz_wasm_bundle
  fuzz_hash
  fuzz_mem
  fuzz_mem_mt
  fuzz_cque_mt
  fuzz_fs_vfs
  fuzz_lex_parse
  fuzz_loader
  fuzz_block_backend
)

if [[ $# -gt 0 ]]; then
  TARGETS=("$@")
else
  TARGETS=("${ALL_TARGETS[@]}")
fi

BAZEL_TARGETS=()
for t in "${TARGETS[@]}"; do
  BAZEL_TARGETS+=("//tests/fuzz:${t}")
done

aiwn_bazel build "--config=${CONFIG}" "${BAZEL_TARGETS[@]}"

CORPUS_ROOT="${AIWN_FUZZ_CORPUS:-/tmp/aiwn-fuzz-corpus}"
CRASH_ROOT="${AIWN_FUZZ_CRASHES:-$CORPUS_ROOT/crashes}"
mkdir -p "$CORPUS_ROOT" "$CRASH_ROOT"

seed_corpus() {
  local target=$1 cdir=$2
  if [[ -n "$(ls -A "$cdir" 2>/dev/null)" ]]; then
    return
  fi
  case "$target" in
    fuzz_wasm_disasm)
      python3 - "$ROOT/wasm/features_data.js" "$cdir" <<'PY'
import base64, pathlib, re, sys
text = pathlib.Path(sys.argv[1]).read_text()
out = pathlib.Path(sys.argv[2])
for name, b64 in re.findall(r'([A-Za-z0-9_]+):\s*"([A-Za-z0-9+/=]+)"', text):
    (out / f"{name}.wasm").write_bytes(base64.b64decode(b64))
PY
      ;;
    fuzz_lzw)
      local n=0
      for f in "$ROOT"/Doc/*.DD.Z; do
        [[ -f "$f" ]] || continue
        printf '\x00\x40' > "$cdir/seed_${n}"
        head -c 4094 "$f" >> "$cdir/seed_${n}"
        n=$((n + 1))
        [[ $n -ge 20 ]] && break
      done
      ;;
    fuzz_lex_parse)
      local n=0
      for f in "$ROOT"/tests/t/*.HC; do
        [[ -f "$f" ]] || continue
        printf '\x01' > "$cdir/seed_${n}.hc"
        head -c 4095 "$f" >> "$cdir/seed_${n}.hc"
        n=$((n + 1))
        [[ $n -ge 30 ]] && break
      done
      ;;
  esac
}

export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1:symbolize=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1}"
export TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}"

for t in "${TARGETS[@]}"; do
  cdir="$CORPUS_ROOT/$t"
  mkdir -p "$cdir"
  seed_corpus "$t" "$cdir"

  extra_args=(
    -max_total_time="$SECS"
    -max_len=4096
    -rss_limit_mb=4096
    -artifact_prefix="$CRASH_ROOT/${t}-"
    -print_final_stats=1
  )
  if [[ "$t" == "fuzz_lex_parse" && -f "$ROOT/tests/fuzz/holyc.dict" ]]; then
    extra_args+=(-dict="$ROOT/tests/fuzz/holyc.dict")
  fi
  if (( JOBS > 1 )); then
    extra_args+=(-jobs="$JOBS" -workers="$JOBS")
  fi

  echo "=== Fuzzing $t (${CONFIG}, ${SECS}s, jobs=${JOBS}) ==="
  log_dir="$CORPUS_ROOT/logs/$t"
  mkdir -p "$log_dir"
  (cd "$log_dir" && "$ROOT/bazel-bin/tests/fuzz/$t" "$cdir" "${extra_args[@]}") || true
done

echo "=== Fuzzing Campaign Crash Artifacts ($CRASH_ROOT) ==="
ls -lh "$CRASH_ROOT" 2>/dev/null || true
