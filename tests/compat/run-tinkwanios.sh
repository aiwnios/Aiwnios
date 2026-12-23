#!/usr/bin/env bash
# Run one unmodified upstream program on an already staged native T: drive.
set -euo pipefail
# ClassRep may emit extended HolyC glyphs and no newline before BF PASS.
export LC_ALL=C

bin=${1:?missing aiwnios executable}
stage=${2:?missing test drive}
fixture=${3:?missing Tinkwanios fixture}
cp "$fixture" "$stage/TinkFixture.HC"
if [[ ${fixture##*/} == RmParTest.HC ]]; then
  cp "${fixture%/*}"/{RmParens,RmParTestCases,RmParExpected}.HC "$stage/"
fi
cat > "$stage/run_tinkwanios.HC" <<'HC'
#include "TinkFixture.HC";
"TINKWANIOS_FIXTURE_DONE\n";
ExitAiwnios(0);
HC

# The command shell can return status zero after a HolyC compile error.
rc=0
out=$("$bin" -dc -t "$stage" run_tinkwanios.HC 2>&1) || rc=$?
if ((rc != 0)); then
  printf '%s\n' "$out"
  echo "run-tinkwanios.sh: ${fixture##*/} failed with exit code $rc" >&2
  exit 1
fi
printf '%s\n' "$out"
if grep -Eq 'ERROR:|BF FAIL ' <<< "$out"; then exit 1; fi
grep -Eq '^TINKWANIOS_FIXTURE_DONE[[:space:]]*$' <<< "$out"
case "${fixture##*/}" in
  Bitfield.HC)
    # Check every call in the pinned suite, not just a nonzero pass count.
    grep -Fq '0x3 [bit 0, width 4]' <<< "$out"
    grep -Fq '0xA [bit 4, width 4]' <<< "$out"
    grep -Fq '0x1ABC [bit 3, width 13]' <<< "$out"
    [[ $(grep -c 'BF PASS ' <<< "$out") == 65 ]]
    grep -Eq '^BF RESULT pass 65 fail 0[[:space:]]*$' <<< "$out"
    ;;
  BitfieldEdges.HC)
    grep -Eq '^BF EDGES OK[[:space:]]*$' <<< "$out"
    ;;
  FirstSize.HC)
    grep -Eq '48 byte sized "Student" object\.' <<< "$out"
    grep -Eq '40 byte sized "School" object\.' <<< "$out"
    grep -Fq 'ClassCpy(&b,&a) copied 48 bytes' <<< "$out"
    grep -Fq 'b is "Grace Hopper", age 85.' <<< "$out"
    grep -Fq 'After ZeroClass(&b): "", age 0.' <<< "$out"
    grep -Fq 'ClassCpy(backup,roster,3) copied 144 bytes' <<< "$out"
    for i in 0 1 2; do
      grep -Fq "backup[$i] is \"Grace Hopper\", age $i." <<< "$out"
    done
    ;;
  RmParTest.HC)
    grep -Eq '^RmParTest: PASS -- 2255 bytes match RmParExpected.HC[[:space:]]*$' <<< "$out"
    cmp "$stage/Tmp/RmParTestCases.HC" "$stage/RmParExpected.HC"
    ;;
  CompilerFix.HC)
    grep -Eq '^Test passed![[:space:]]*$' <<< "$out"
    ;;
  FirstSizeEdge.HC)
    grep -Eq '^FIRSTSIZE_EDGE_PASS[[:space:]]*$' <<< "$out"
    ;;
  *)
    echo "Missing output checks for $fixture" >&2
    exit 2
    ;;
esac
