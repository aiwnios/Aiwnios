#!/bin/bash
# AIWN: host-emulation compile check for the BSD/amd64 runtime.
# No BSD cross toolchain is installed in this environment, so every C/C++
# translation unit is compiled with -fsyntax-only under the target's predefined
# OS macro, a small shim tree for the BSD-only libc bits, and the CMake-
# generated AIWN_OS_* switches.  This checks the source, not the link/runtime.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT" || exit 1
CC=${CC:-gcc}
CXX=${CXX:-g++}
BASE="-std=gnu11 -D_GNU_SOURCE=1 -I. -Ic -Ibuild/c \
      -Ivendor/argtable3/src -Ivendor/isocline/include -Ivendor/mir \
      -I/usr/include/SDL2 -Wall -Wno-unused-parameter -Wno-int-conversion \
      -Wno-pointer-sign -Wno-incompatible-pointer-types -Wno-format"
pass=0; fail=0
for os in openbsd netbsd; do
  UPPER=$(printf '%s' "$os" | tr '[:lower:]' '[:upper:]')
  SHIM="-Itests/bsd_emu/common -Itests/bsd_emu/$os -include tests/bsd_emu/$os.h"
  DEF="-D__${UPPER}__=1"
  echo "=== $UPPER compile-emulation ==="
  for src in c/*.c; do
    case "$src" in
      c/hash.cc|c/wasm_misc.c) continue ;;
    esac
    if $CC $BASE $DEF $SHIM -fsyntax-only "$src" 2>/tmp/bsd_emu_err; then
      pass=$((pass+1))
    else
      fail=$((fail+1))
      echo "FAIL $src"
      head -20 /tmp/bsd_emu_err | sed 's/^/    /'
    fi
  done
  for src in c/hash.cc vendor/mir/mir.cc vendor/mir/mir-gen.cc; do
    if $CXX -std=gnu++17 -fpermissive -fno-exceptions -fno-rtti \
         -D_GNU_SOURCE=1 -D__${UPPER}__=1 \
         -I. -Ic -Ibuild/c -Ivendor/mir -Ivendor/abseil \
         -Itests/bsd_emu/common -Itests/bsd_emu/$os \
         -include tests/bsd_emu/$os.h -fsyntax-only "$src" \
         2>/tmp/bsd_emu_err; then
      pass=$((pass+1))
    else
      fail=$((fail+1))
      echo "FAIL $src"
      head -20 /tmp/bsd_emu_err | sed 's/^/    /'
    fi
  done
  if $CC -std=gnu11 -D_GNU_SOURCE=1 -D__${UPPER}__=1 \
       -Ivendor/mimalloc/include -Itests/bsd_emu/common -Itests/bsd_emu/$os \
       -include tests/bsd_emu/$os.h -fsyntax-only \
       vendor/mimalloc/src/static.c 2>/tmp/bsd_emu_err; then
    pass=$((pass+1))
  else
    fail=$((fail+1))
    echo "FAIL vendor/mimalloc/src/static.c"
    head -20 /tmp/bsd_emu_err | sed 's/^/    /'
  fi
done
echo "=== compile-emulation pass=$pass fail=$fail"
[ "$fail" -eq 0 ]
