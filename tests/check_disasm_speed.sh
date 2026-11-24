#!/bin/bash
# Performance regression guard for the x86-64 disassembler.
#
# Disassembles Z80Run (Community/CPM/Z802.HC, ~21KB of code) via Uf() and
# checks both that the output is complete and that it finishes quickly.
# Before the Doc/DocPrint hot-path fixes this took seconds (10s reported on
# slower machines); a healthy run is well under a second on this host.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
BENCH=$HERE/new/z80bench
mkdir -p "$BENCH"

# The benchmark copies are derived from the committed sources so the test
# is reproducible after a rebuild.  Remove top-level code that would launch
# the CP/M emulator or initialise the GUI.
cp "$ROOT/Community/CPM/Z802.HC" "$BENCH/Z802.HC"
cp "$ROOT/Community/CPM/ANSI.HC" "$BENCH/ANSI.HC"
sed -i \
  -e '1c\// removed for bench: was #exe {Cd(__DIR__);;};' \
  -e '1864c\  // removed for bench: was Z80Run;' \
  -e '1906,1907c\// removed for bench: was CCP; Exit;' \
  "$BENCH/Z802.HC"
sed -i '249,251c\// removed for bench: was WinBorder/WinMax/Fs->draw_it' "$BENCH/ANSI.HC"
ln -sf "$ROOT/HCRT2.BIN" "$BENCH/HCRT2.BIN"
ln -sf "$ROOT/HCRT2.DBG.Z" "$BENCH/HCRT2.DBG.Z"
cat > "$BENCH/driver.HC" <<'HC'
#include "Z802.HC";
DocMax;
Uf("Z80Run");
HC

s=$(date +%s%N)
timeout 4 "$ROOT/aiwnios" -c -t "$BENCH" driver.HC > "$BENCH/disasm.log" 2>&1
rc=$?
e=$(date +%s%N)
ms=$(( (e-s)/1000000 ))
echo "Z80Run Uf: ${ms} ms (rc=$rc), $(wc -l < "$BENCH/disasm.log") lines"
[ "$rc" -eq 0 ] || { echo "FAIL: Uf exited $rc" >&2; exit 1; }
grep -aq 'Code Size:54EE' "$BENCH/disasm.log" || {
  echo "FAIL: incomplete disassembly" >&2; tail -5 "$BENCH/disasm.log"; exit 1; }
grep -a '&Z80Run+0x54ED' "$BENCH/disasm.log" | grep -aq 'RET' || {
  echo "FAIL: final RET missing" >&2; exit 1; }
bogus=$(grep -aE '\b(STC|OUTSB|OUTSD|OUTSW|ENTER|XLATB|FADDP)\b' "$BENCH/disasm.log" | wc -l)
[ "$bogus" -eq 0 ] || { echo "FAIL: $bogus bogus mnemonics" >&2; exit 1; }
# 3s is far above the optimised time but far below the old multi-second stall.
[ "$ms" -lt 3000 ] || { echo "FAIL: too slow (${ms} ms)" >&2; exit 1; }
echo "PASS: Z80Run disassembly ${ms} ms, complete and clean"
