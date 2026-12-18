# Sorting, allocator and worker verification handoff

The audit compared AIR main `fb15019f4c7282d9eed601c14a1ed395e72825dc`,
Aiwnios main `e7ba82afd5a16fbff735ebfbc1790de477bcf600` and that Aiwnios
revision's AIR gitlink `a1945db3a3484b503d975f3b5fd996d4edd0324a`. Models
and tests are separate from implementation changes.

| Scope | Verified evidence | Uncovered |
|---|---|---|
| AIR stable sort | Actual `air/sort.h` with native Clang ASan+UBSan: 46,233 small permutations, 131,070 binary inputs, 720,720 node-power intervals, and adverse input and fallback checks. Five Z3 obligations pass; partitions are bounded to 4 entries and merges to 5. Separate candidate `ce29509` (parent `a1945db3`): native ASan+UBSan independently verified 245,025 bounded merge pairs and 232,155 stretched pairs in both scratch modes, plus 168 stable-oracle comparisons including 12 injected scratch-allocation failures. | Full algorithm proof for all sizes/comparators and target-specific native runs. |
| Aiwnios typed C sort | Exact main header under native Clang ASan+UBSan: 58,320 words, 160,084 guarded merges, four scratch-ownership cases. RV64 QEMU, Wine and Node cover the same header (identical hash to candidate `85a0906`). | Native non-Linux target verification. |
| HolyC sort | Main's real HolyC guest fixture `native_qsort_test` passes under the native Linux x86-64 runtime. | Only the fixture's cases and this runtime configuration. |
| Common data heap | TLC: 50,417 distinct states, 0 queued, finite ownership model. Real main `mem.c`: native Linux x86-64 ASan+UBSan and Linux RV64/QEMU pass 3,072 concurrent allocations and frees including 48 ownership transfers, plus 404 baseline alloc/frees. | TSan is not clean. Disabled/normal mode is tested serially, mode transition is quiescent and heap destruction follows joins. No exhaustive proof of all real split/coalesce states, NUMA policy or foreign memory mappings. |
| Linux POSIX and WASM scheduler | Existing scheduler explorer passes 3 positive and 3 negative controls; 3 C11 pthread fixtures pass ASan+UBSan. Current real-code C tests exercise compiled Linux `multic_posix.inc` (4,000 concurrent sleep/wake rounds) and a host-shimmed WASM owner path. The native Linux runtime's `native_mp_threads_test` also passes. | Abstract and shim checks do not prove native scheduler/JSPI lifecycle. |
| POSIX worker quiescence | TLA+ 2/3 clients: 1,948/17,500 distinct states, 0 queued. | Real OS resource publication/teardown and native macOS/FreeBSD variants. |
| OpenBSD / NetBSD executable mapping | TLA+ W^X ownership 2/3 clients: 2,500/24,336 distinct states, 0 queued. Actual platform tree logic with Linux mapping shim passes two build variants, 20,000 deterministic oracle operations and 240,000 reads + 16,000 mutations per variant. | No native BSD mapping or instruction-cache tests; POSIX model is not a BSD kernel result. |
| Win32 | TLA+: 4,850 distinct states, 0 queued; three deliberate mutants each trip their intended invariant. Candidate `6edd974` PE built with MinGW and passed under Wine: 48 FIFO handoffs, 24 timer-only sleeps, two four-worker cohorts join. | Wine covered WaitableTimer, not Timer2 or native Windows. Candidate PE result is not proof of main's full Windows production lifecycle. |
| Haiku / E2K | No native runs in this handoff. | Native allocator and thread lifecycle. E2K and Haiku have distinct platform code. |

## Rerun

Inside this Aiwnios checkout (native Linux x86-64 with libnuma development
files for the allocator, and a known-good TLC JAR):

```sh
tmp=$(mktemp -d)
clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -I. \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  tests/test_aiwn_sort_invariants.c -o "$tmp/aiwn-sort"
"$tmp/aiwn-sort"
clang -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -Ic \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  tests/mc/test_heap_ownership.c c/mem.c c/cque.c -lnuma -o "$tmp/heap"
"$tmp/heap"
(cd specs && java -cp "$TLA2TOOLS_JAR" tlc2.TLC -workers 2 \
  -metadir "$tmp/heap.states" -config AiwnHeapOwnership.cfg AiwnHeapOwnership.tla)
sh specs/aiwn-winmt-check.sh "$TLA2TOOLS_JAR" "$tmp/win"
sh specs/aiwn-bsd-posix-ownership-check.sh "$TLA2TOOLS_JAR" "$tmp/bsd-posix"
AIWN_MC_SKIP_TLC=1 bash scripts/test-mc.sh
```

The native guest smoke tests were run through Bazel on JDK 21, with the
Aiwnios-pinned AIR gitlink checked out:

```sh
bazel --server_javabase=/usr/lib/jvm/java-21-openjdk test \
  //tests:native_qsort_test //tests:native_mp_threads_test --test_output=errors
```

Inside the AIR checkout with Python `z3-solver` installed:

```sh
clang -std=gnu11 -Iinclude -O1 -g -fsanitize=address,undefined \
  -fno-sanitize-recover=all tests/mc/verify_sort.c -o /tmp/air-sort-verify
/tmp/air-sort-verify    # Require real_sort_h=1 in its output.
python3 tests/mc/verify_sort_z3.py
```

The Win32 mutant configurations are diagnostic controls, not evidence that
the Windows implementation exhibits the respective counterexamples. The tested
ordinary Linux worker harness reports allocator races under TSan; the x86
inline-assembly locks are opaque to TSan, but a control replacing only the
locked bit set/reset with instrumentable sequentially consistent byte atomics
still reports an allocator metadata race. The instrumented control is not a
production code change. Do not waive this as a sanitizer artifact without
separately auditing and repairing the allocator's locking discipline.
