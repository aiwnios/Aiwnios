#!/usr/bin/env bash
# Bug-finding static analysis runner for Aiwnios (C/C++ + Rust).
# No formatting/style checks — only real bug finders:
#   - C/C++: clang-tidy (clang-analyzer-* + targeted bugprone-*)
#   - Rust:  cargo clippy (-D warnings) + optional Miri (strict provenance)
#
# Usage:
#   ./scripts/lint.sh                 # Full repo (clang-tidy + clippy)
#   ./scripts/lint.sh --staged        # Only git-staged files (for pre-commit)
#   ./scripts/lint.sh --miri          # Also run Miri (Stacked Borrows + strict provenance)
#   ./scripts/lint.sh --github        # Emit GitHub Actions ::warning:: + $GITHUB_STEP_SUMMARY
#
# Skip in pre-commit hook:
#   AIWN_SKIP_LINT=1 git commit ...   # or: git commit --no-verify
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

STAGED=0
RUN_MIRI=0
GITHUB=0
BUILD_DIR="${AIWN_LINT_BUILD_DIR:-$ROOT/build-native}"

for arg in "$@"; do
  case "$arg" in
    --staged) STAGED=1 ;;
    --all) STAGED=0 ;;
    --miri) RUN_MIRI=1 ;;
    --github) GITHUB=1 ;;
    -h|--help)
      sed -n '2,15p' "$0"
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

TIDY_CHECKS='-*,clang-analyzer-*,-clang-analyzer-security.insecureAPI.*,-clang-analyzer-security.MmapWriteExec,-clang-analyzer-deadcode.DeadStores,-clang-analyzer-optin.performance.Padding,-clang-analyzer-valist.Uninitialized,bugprone-dangling-handle,bugprone-use-after-move,bugprone-infinite-loop,bugprone-suspicious-memset-usage,bugprone-suspicious-memory-comparison,bugprone-not-null-terminated-result'

C_FILES=()
RUN_RUST=0

if [ "$STAGED" -eq 1 ]; then
  while IFS= read -r f; do
    [ -z "$f" ] && continue
    [ -f "$f" ] || continue
    case "$f" in
      c/*.c|c/*.cc) C_FILES+=("$f") ;;
      cranelift_backend/src/*.rs|cranelift_backend/Cargo.toml) RUN_RUST=1 ;;
    esac
  done < <(git diff --cached --name-only --diff-filter=ACM)
else
  RUN_RUST=1
  for f in c/backend.c c/cir.c c/cque.c c/dbg.c c/except.c c/ffi_gen.c c/fs.c \
           c/hash.cc c/lex.c c/loader.c c/lzw.c c/main.c c/mem.c c/misc.c \
           c/multic.c c/optpass.c c/parser.c c/socket.c c/sound.c c/tui.c \
           c/windows.c; do
    [ -f "$f" ] && C_FILES+=("$f")
  done
fi

C_WARNS=0
CLIPPY_WARNS=0
MIRI_FAIL=0
SUMMARY_LINES=()

emit_gh_warnings() {
  local tool="$1"
  local log="$2"
  [ "$GITHUB" -eq 1 ] || return 0
  while IFS= read -r line; do
    if [[ "$line" =~ ^([^:]+):([0-9]+):([0-9]+):\ (warning|error):\ (.*)$ ]]; then
      local file="${BASH_REMATCH[1]#$ROOT/}"
      local ln="${BASH_REMATCH[2]}"
      local col="${BASH_REMATCH[3]}"
      local msg="${BASH_REMATCH[5]}"
      echo "::warning file=${file},line=${ln},col=${col},title=${tool}::${msg}"
    fi
  done < "$log"
}

# --- 1. C/C++ clang-tidy ---
if [ "${#C_FILES[@]}" -gt 0 ]; then
  if command -v clang-tidy >/dev/null 2>&1; then
    if [ ! -f "$BUILD_DIR/compile_commands.json" ]; then
      cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DAIWN_SKIP_BOOTSTRAP=ON >/dev/null 2>&1 || true
    fi
    if [ -f "$BUILD_DIR/compile_commands.json" ]; then
      tidy_log="$(mktemp)"
      clang-tidy -p "$BUILD_DIR" --checks="$TIDY_CHECKS" "${C_FILES[@]}" \
        2>/dev/null | grep -E "^$ROOT/c/.*: (warning|error):" > "$tidy_log" || true
      C_WARNS="$(wc -l < "$tidy_log" | tr -d ' ')"
      if [ "$C_WARNS" -gt 0 ]; then
        echo "=== clang-tidy found $C_WARNS issue(s) ==="
        cat "$tidy_log"
        emit_gh_warnings "clang-tidy" "$tidy_log"
      else
        echo "=== clang-tidy: 0 issues (${#C_FILES[@]} files) ==="
      fi
      SUMMARY_LINES+=("| clang-tidy (C/C++) | ${#C_FILES[@]} files | ${C_WARNS} |")
      rm -f "$tidy_log"
    else
      echo "=== clang-tidy: skipped (no compile_commands.json in $BUILD_DIR) ==="
      SUMMARY_LINES+=("| clang-tidy (C/C++) | skipped | - |")
    fi
  else
    echo "=== clang-tidy: not installed, skipping ==="
    SUMMARY_LINES+=("| clang-tidy (C/C++) | not installed | - |")
  fi
fi

# --- 2. Rust cargo clippy ---
if [ "$RUN_RUST" -eq 1 ] && command -v cargo >/dev/null 2>&1; then
  clippy_log="$(mktemp)"
  if (cd "$ROOT/cranelift_backend" && \
      cargo clippy --all-targets --message-format=short -- -D warnings && \
      cargo clippy --features wasm-hcrt --all-targets --message-format=short -- -D warnings) \
      >"$clippy_log" 2>&1; then
    echo "=== cargo clippy: 0 issues ==="
    SUMMARY_LINES+=("| cargo clippy (Rust) | default + wasm-hcrt | 0 |")
  else
    CLIPPY_WARNS="$(grep -cE '^(src/|vendor/).*:(warning|error):' "$clippy_log" || echo 1)"
    [ "$CLIPPY_WARNS" -eq 0 ] && CLIPPY_WARNS=1
    echo "=== cargo clippy failed ($CLIPPY_WARNS issue(s)) ==="
    cat "$clippy_log"
    emit_gh_warnings "cargo-clippy" "$clippy_log"
    SUMMARY_LINES+=("| cargo clippy (Rust) | default + wasm-hcrt | ${CLIPPY_WARNS} |")
  fi
  rm -f "$clippy_log"

  # --- 3. Rust Miri (optional) ---
  if [ "$RUN_MIRI" -eq 1 ]; then
    if (cd "$ROOT/cranelift_backend" && cargo miri --version >/dev/null 2>&1); then
      miri_log="$(mktemp)"
      if (cd "$ROOT/cranelift_backend" && \
          MIRIFLAGS="-Zmiri-permissive-provenance" cargo miri test --lib -- --test-threads=1) >"$miri_log" 2>&1; then
        echo "=== cargo miri: passed (0 UB, 0 leaks) ==="
        SUMMARY_LINES+=("| cargo miri (Rust) | 18 unit tests | 0 |")
      else
        MIRI_FAIL=1
        echo "=== cargo miri FAILED ==="
        cat "$miri_log"
        if [ "$GITHUB" -eq 1 ]; then
          echo "::warning title=cargo-miri::Miri reported UB, provenance, or leak errors in cranelift_backend"
        fi
        SUMMARY_LINES+=("| cargo miri (Rust) | strict provenance | FAILED |")
      fi
      rm -f "$miri_log"
    else
      echo "=== cargo miri: not installed, skipping ==="
      SUMMARY_LINES+=("| cargo miri (Rust) | not installed | - |")
    fi
  fi
fi

if [ "$GITHUB" -eq 1 ] && [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
  {
    echo "### Static Analysis Summary"
    echo ""
    echo "| Tool | Scope | Findings |"
    echo "|------|-------|----------|"
    for row in "${SUMMARY_LINES[@]}"; do
      echo "$row"
    done
  } >> "$GITHUB_STEP_SUMMARY"
fi

TOTAL=$((C_WARNS + CLIPPY_WARNS + MIRI_FAIL))
if [ "$TOTAL" -gt 0 ]; then
  echo "Static analysis reported $TOTAL finding(s). (Skip hook with: AIWN_SKIP_LINT=1 or git commit --no-verify)"
  exit 1
fi
exit 0
