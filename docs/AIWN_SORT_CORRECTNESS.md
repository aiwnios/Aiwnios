# Bounded invariants for the typed runtime sort

`tests/test_aiwn_sort_invariants.c` exercises the real implementation of
`AIWN_DEFINE_SORT` in `c/aiwn_sort.h` without SDL, bootstrapping the VM or
reimplementing the algorithm. Its independent reference scans each key
class left-to-right, producing an exact stable output of record identities
and payloads. Matching the reference implies sorted order, permutation and
stability for the tested inputs. Guards are compared field-by-field, not
through padding.

- Every three-key word of length 6–9, ascending and descending: 58,320
  cases using `INT64_MIN`, 0 and `INT64_MAX`. The original suite retains
  its existing small-network, pattern and large-input coverage.
- Every pair of sorted three-key runs of lengths 0–8, both orders:
  160,084 merge/capacity cases. Zero, insufficient and exactly sufficient
  scratch exercise 91,062 active in-place, 27,432 left-buffered and 18,648
  right-buffered cases. The remainder exercise already-ordered/empty runs.
  Guards verify that merge changes stay inside each input and scratch slice;
  buffered cases also confirm that the selected scratch was used.
- Four public-entry cases for a wide, payload-bearing record: sorted
  input with no heap scratch, allocation/free of one scratch block,
  a legitimate NULL scratch allocation with correct fallback, then a
  successful subsequent sort. The allocation hook is confined to this
  test instantiation; it does not change the process allocator.

Typical invocations from the repository root:

```sh
bazel test //tests:test_aiwn_sort_invariants
cc -std=gnu11 -O2 -Wall -Wextra -Werror -I. \
   tests/test_aiwn_sort_invariants.c -o /tmp/aiwn-sort-invariants
/tmp/aiwn-sort-invariants

clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -I. \
   -fsanitize=address,undefined -fno-sanitize-recover=all \
   tests/test_aiwn_sort_invariants.c -o /tmp/aiwn-sort-invariants-san
/tmp/aiwn-sort-invariants-san

riscv64-linux-gnu-gcc -std=gnu11 -O2 -static -I. \
   tests/test_aiwn_sort_invariants.c -o /tmp/aiwn-sort-invariants-rv64
qemu-riscv64 /tmp/aiwn-sort-invariants-rv64

emcc -std=gnu11 -O2 -sENVIRONMENT=node -I. \
   tests/test_aiwn_sort_invariants.c -o /tmp/aiwn-sort-invariants.js
node /tmp/aiwn-sort-invariants.js

x86_64-w64-mingw32-gcc -std=gnu11 -O2 -I. \
   tests/test_aiwn_sort_invariants.c -o /tmp/aiwn-sort-invariants.exe
wine /tmp/aiwn-sort-invariants.exe
```

These are bounded correctness checks, not a proof for arbitrary lengths,
element types or comparators. QEMU, Wine and Node cover those configurations
and do not replace native OS/hardware testing. This is the typed C header,
not the separate HolyC `Src/QSort.HC` or the whole runtime allocator.
