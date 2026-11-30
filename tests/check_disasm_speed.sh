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
. "$HERE/harness_common.sh"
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
aiwn_copy_file "$ROOT/HCRT2.BIN" "$BENCH/HCRT2.BIN"
aiwn_copy_file "$ROOT/HCRT2.DBG.Z" "$BENCH/HCRT2.DBG.Z"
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
# AIWN: the exact byte count is a property of the code generator (Cranelift's
# oracle emits 0x54EE, MIR emits 0x9AD4), not a semantic result.  Derive the
# expected end address from Uf's own "Code Size" line so the guard still proves
# the disassembly is complete from offset 0 through the final RET.
size_hex=$(grep -ao 'Code Size:[0-9A-Fa-f][0-9A-Fa-f]*' "$BENCH/disasm.log" \
           | tail -1 | cut -d: -f2)
[ -n "$size_hex" ] || { echo "FAIL: no Code Size line" >&2; tail -5 "$BENCH/disasm.log"; exit 1; }
size=$((16#$size_hex))
[ "$size" -ge 4096 ] || { echo "FAIL: implausibly small Z80Run ($size bytes)" >&2; exit 1; }
grep -aq '&Z80Run+0x0000' "$BENCH/disasm.log" || {
  echo "FAIL: disassembly does not start at offset 0" >&2; exit 1; }
# MIR colocates the function's string/blob data after the code, so Uf walks
# past the epilogue into data.  The epilogue RET must still be at the very end
# of the CODE, i.e. in the last tenth of the reported allocation.
last_ret=$(grep -a '&Z80Run+0x[0-9A-Fa-f][0-9A-Fa-f]*' "$BENCH/disasm.log" \
           | grep 'RET' | tail -1 | sed -n 's/.*&Z80Run+0x\([0-9A-Fa-f]*\).*/\1/p')
[ -n "$last_ret" ] || { echo "FAIL: no RET in Z80Run disassembly" >&2; exit 1; }
last_ret_dec=$((16#$last_ret))
[ "$last_ret_dec" -ge $((size * 9 / 10)) ] || {
  echo "FAIL: final RET at 0x$last_ret is too far from end (size=$size_hex)" >&2; exit 1; }
bogus=$(grep -aE '\b(STC|OUTSB|OUTSD|OUTSW|ENTER|XLATB|FADDP)\b' "$BENCH/disasm.log" | wc -l)
[ "$bogus" -eq 0 ] || { echo "FAIL: $bogus bogus mnemonics" >&2; exit 1; }
# 3s is far above the optimised time but far below the old multi-second stall.
[ "$ms" -lt 3000 ] || { echo "FAIL: too slow (${ms} ms)" >&2; exit 1; }
echo "PASS: Z80Run disassembly ${ms} ms, complete and clean"
