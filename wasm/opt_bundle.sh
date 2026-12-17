#!/bin/sh
# Run verified intra-function Binaryen passes on an HCRT2.BIN bundle via
# wasm/extract_bundle.py --optimize-hcrt (preserving exact function numbering,
# element table order, passive data segment, and -g names for CallerRep/Prof).
#
# Full module-level -O2 is unsafe here because Binaryen reorders/eliminates
# defined functions and shifts the image's table indices; intra-function passes
# in WASM_OPT_SAFE_PASSES avoid any cross-function renumbering.
#
# Usage:
#   wasm/opt_bundle.sh [HCRT2.BIN] [OUT_BUNDLE.wasm]
#     If HCRT2.BIN is omitted, optimizes ./HCRT2.BIN in-place (or copies to OUT_BUNDLE.wasm).
set -eu
src=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
image=${1:-"$src/HCRT2.BIN"}
[ -s "$image" ] || { echo "missing HCRT2 image: $image" >&2; exit 1; }
command -v wasm-opt >/dev/null || { echo 'wasm-opt not installed' >&2; exit 1; }
if [ "${2:-}" != "" ]; then
  tmp=$(mktemp "${TMPDIR:-/tmp}/aiwn-opt-bundle.XXXXXX.bin")
  trap 'rm -f -- "$tmp"' EXIT
  cp "$image" "$tmp"
  python3 "$src/wasm/extract_bundle.py" --check-hcrt --optimize-hcrt "$tmp" "$2"
else
  python3 "$src/wasm/extract_bundle.py" --check-hcrt --optimize-hcrt "$image"
fi
