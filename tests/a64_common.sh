#!/bin/bash
# Shared helpers for the AArch64-only checks.  These run the *cross-built*
# aiwnios under qemu-user; on a native x86_64 build they print SKIP and exit 0
# so the existing native check suite stays unchanged.
#
# Every aiwnios invocation here is bounded with `timeout 4`.  qemu-user is
# slower than native execution but all of these cases finish in ~1.5-3s;
# the only longer bounded runs are the two cross bootstraps (180s each),
# documented in tests/README.md.  GUI is never started by these checks.

# A64_QEMU_SYSROOT can point at a sysroot with the full SDL2 dependency
# closure (e.g. the X11-capable Debian sysroot).  The default stays minimal.
A64_QEMU_SYSROOT=${A64_QEMU_SYSROOT:-/usr/aarch64-linux-gnu}

a64_cross_ready() {
  command -v qemu-aarch64 >/dev/null 2>&1 || return 1
  [ -x "$ROOT/aiwnios" ] || return 1
  readelf -h "$ROOT/aiwnios" 2>/dev/null | grep -q 'Machine:.*AArch64' || return 1
}

a64_skip_if_not_cross() {
  if ! a64_cross_ready; then
    echo "SKIP: AArch64-only check (need cross-built ./aiwnios and qemu-aarch64)"
    exit 0
  fi
}

# Stage a self-contained T: drive.  The stale-BIN trap is real: a cross `-c`
# run needs a cross binary AND two cross bootstraps AND fresh copies of the
# resulting HCRT2.BIN/HCRT2.DBG.Z here.  The AArch64 assembler additionally
# loads Src/AArch64_ops.csv at runtime, so inline asm needs that file too.
a64_stage() {
  RUN=$HERE/new
  mkdir -p "$RUN/Src"
  aiwn_copy_file "$ROOT/HCRT2.BIN" "$RUN/HCRT2.BIN"
  aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$RUN/HCRT2.DBG.Z"
  aiwn_copy_file "$ROOT/Src/KernelA.HH" "$RUN/Src/KernelA.HH"
  aiwn_copy_file "$ROOT/Src/AArch64_ops.csv" "$RUN/Src/AArch64_ops.csv"
}

# Run a HolyC source from the staged T: drive under qemu with a hard bound.
a64_run() {
  local src=$1
  (cd "$RUN" && timeout 4 env \
    LD_LIBRARY_PATH="${A64_QEMU_LIB_PATH:-/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu}" \
    qemu-aarch64 -L "$A64_QEMU_SYSROOT" "$ROOT/aiwnios" -dc "$src" 2>&1)
}

# Drop the expected bootstrap warnings so marker comparisons are stable.
a64_clean() {
  grep -av 'WARNING:\|ERROR: File not found\|&PrintErr'
}

# Cmp() writes 'ARM\0' on aarch64 but HolyC Load() insists on 'TOSB' (the
# same patch the x86 AOT checks apply).  Driver template: compiles SRC,
# fixes the signature and loads the module; prints a done marker.
a64_aot_driver() {
  local src=$1 out=$2
  cat > "$RUN/$out" <<HC
U0 Main() {
  Cmp("$src",NULL,NULL);
  I64 sz;
  U8 *b=FileRead("$src.BIN.Z",&sz);
  if(!b) { "A64_FAIL: no BIN for $src\n"; return; }
  b[4]='T'; b[5]='O'; b[6]='S'; b[7]='B';
  FileWrite("$src.BIN.Z",b,sz);
  Load("$src.BIN.Z");
  "A64_AOT_LOAD_DONE\n";
}
Main;
HC
}
