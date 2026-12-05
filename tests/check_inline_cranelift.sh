#!/bin/bash
# AIWN: verify the cranelift backend's inlining pass actually fires during
# bootstrap, in both JIT and AOT namespaces, and leaves non-candidate calls
# alone.  Works for the MIR backend too (it prints the same debug prefix).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
fail=0
check() {
  if printf '%s\n' "$1" | grep -aq "$2"; then echo "PASS: $3"; else echo "FAIL: $3" >&2; fail=1; fi
}

out=$(cd "$ROOT" && timeout 10 env AIWN_INLINE_DBG=1 "$ROOT/aiwnios" -db 2>&1)
# IR-unification lineage dropped one warning; accept both baselines.
# (1712 since the duplicate BreakUnlock definition was deleted on WASM work.)
check "$out" '^Errs:0 Warns:171[234]' 'bootstrap stayed at the healthy baseline'
jit=$(printf '%s\n' "$out" | grep '\[AIWN-INLINE\].* <- ' | grep -v '\[aot\]' | wc -l)
aot=$(printf '%s\n' "$out" | grep '\[AIWN-INLINE\].* <- .*\[aot\]' | wc -l)
[ "$jit" -gt 0 ] && echo "PASS: JIT inlines=$jit" || { echo "FAIL: no JIT inlines" >&2; fail=1; }
[ "$aot" -gt 0 ] && echo "PASS: AOT inlines=$aot" || { echo "FAIL: no AOT inlines" >&2; fail=1; }
# MIR prints the cumulative counter on its per-function summary lines;
# Cranelift prints a dedicated final summary line.
stats=$(printf '%s\n' "$out" | grep '\[AIWN-INLINE\].*inlined=' | tail -1)
check "$stats" 'inlined=[1-9]' 'inline counter advanced'
# Cranelift reports how many indirect thunk calls stayed calls; MIR does not
# track that counter because its candidate registry only accepts direct names.
if printf '%s\n' "$stats" | grep -aq 'indirect='; then
  check "$stats" 'indirect=[1-9]' 'indirect C-import calls remain calls'
else
  echo "SKIP: indirect-call counter (MIR backend)"
fi
exit $fail
