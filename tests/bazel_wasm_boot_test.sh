#!/usr/bin/env bash
set -euo pipefail

HARNESS="$PWD/${1:?missing node_harness.js}"
SITE_INDEX="$PWD/${2:?missing wasm_site/index.html}"
SITE_DIR="$(dirname "$SITE_INDEX")"
OUT="${TEST_TMPDIR:-$(mktemp -d)}/wasm_boot"
mkdir -p "$OUT"

exec node "$HARNESS" \
  --site "$SITE_DIR" \
  --wait 4 \
  --timeout 30 \
  --png "$OUT/boot.png" \
  --text "$OUT/boot.txt"
