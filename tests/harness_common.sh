#!/bin/bash
# Shared helpers for the HolyC test harness.
#
# AIWN: run directories must be SELF-CONTAINED COPIES, not symlinks into the
# repo.  Symlinks caused two classes of confusing failures:
#   * a stale/absent `tests/new/Src` symlink made AOT sources that
#     `#include "Src/KernelA.HH"` fail with "File not found: T:/Src";
#   * `cp` into a symlinked HCRT2.BIN could write back into the source tree.
# `aiwn_copy_file` removes any existing link before copying, so a test can
# never mutate the repository through a stale link.
aiwn_copy_file() {
  local src=$1 dst=$2
  [ -f "$src" ] || return 1
  mkdir -p "$(dirname "$dst")"
  rm -f "$dst"
  cp "$src" "$dst"
}
