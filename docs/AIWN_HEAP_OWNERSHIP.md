# Bounded data-heap ownership verification

This checks ordinary alloc/free, bucket reuse, disjoint live allocations,
and exact accounting. It does not exercise unsupported allocation inputs,
code mappings, fault delivery, simultaneous concurrent allocation, or
platform-specific addressability checks.

## Abstraction: per-arena small free lists

`tests/specs/AiwnHeapOwnership.tla` starts after arena selection and abstracts
allocation, release and a legal transfer of a live allocation between two
actors as atomic actions. It checks that an unused/live block never
appears in a free list; every free block appears exactly once in the
original heap, arena and class; attach/reuse establishes one current
holder; and each heap's charged bytes equal its live blocks' charges.
A transfer changes the holder, not the backing heap or arena.

`AiwnHeapOwnership.cfg` fixes two heaps, two arenas per heap, two actors,
three blocks, two small classes (64/128 bytes), and at most six operations.
The separate buddy/page model is `AiwnMemCir.tla`. The current model
neither proves allocator locks or a memory model, nor simulates all
large allocation behavior.

```sh
tmp=$(mktemp -d)
cp tests/specs/AiwnHeapOwnership.{tla,cfg} "$tmp/"
(cd "$tmp" && java -cp "$TLA2TOOLS_JAR" tlc2.TLC \
  -workers 2 AiwnHeapOwnership.tla)
```

Local TLC 2.19 tested the exact configured state space: 303,809 states
generated, 50,417 distinct, zero left on the queue, invariants pass.
Separate temporary abstract controls (skip a release debit, or return a
block to the other arena) violate the ledger and ownership invariants
respectively. The normal project suite's pinned v1.8 JAR was not used for
this standalone run.

## Concrete counterpart: real C data heaps

`tests/mc/test_heap_ownership.c` links the actual `c/mem.c` allocator and
`c/cque.c` queue helpers. Ordinary operations cover two data heaps,
multiple bucket boundaries and larger separately backed allocations.
The test maintains independent expected per-record charges and payloads;
it checks exact live list ownership, disjoint live records and exact
live and backing byte accounting. It exercises public `MAlloc`,
`CAlloc`, `MSize`, free and heap destruction, default single-owner
and enabled-lock paths, and frees known-owned allocations after joining
their producer. The producer join is the synchronization boundary: there
is no parallel allocation or release in this fixture.

Linux x86-64, GCC (add `-lnuma` when the NUMA development headers are installed):

```sh
cc -std=gnu11 -D_GNU_SOURCE -O2 -Wall -Wextra -pthread -Ic \
  tests/mc/test_heap_ownership.c c/mem.c c/cque.c -lnuma \
  -o /tmp/aiwn-heap-owner
/tmp/aiwn-heap-owner
```

Linux x86-64 sanitizer run:

```sh
clang -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -Ic \
  -fsanitize=address,undefined -fno-sanitize-recover=all \
  tests/mc/test_heap_ownership.c c/mem.c c/cque.c -lnuma \
  -o /tmp/aiwn-heap-owner-san
/tmp/aiwn-heap-owner-san
```

RV64 Linux cross-check using the actual RV64 bit operations:

```sh
riscv64-linux-gnu-gcc -std=gnu11 -D_GNU_SOURCE -O2 -static -pthread -Ic \
  tests/mc/test_heap_ownership.c c/mem.c c/cque.c asm/miscRISCV.s \
  -o /tmp/aiwn-heap-owner-rv64
qemu-riscv64 /tmp/aiwn-heap-owner-rv64
```

All three runs passed 404 allocations and matching frees, 32 exact
small-block reuses, 20 joined handoffs, and 790 ledger checkpoints.

RV64 is an emulated run. GCC also emits an existing
`calloc(sizeof(CHeapCtrl), 1)` argument-order style warning in production
`c/mem.c`; the new fixture alone compiles with warnings treated as errors.

Linux x86-64 ThreadSanitizer run (the allocator locks are compiler-visible
atomics on x86-64, so TSan can see them; on targets that still use the
locked bit operations they are opaque to TSan):

```sh
clang -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread -Ic \
  -fsanitize=thread -fno-omit-frame-pointer \
  tests/mc/test_heap_ownership.c c/mem.c c/cque.c -lnuma \
  -o /tmp/aiwn-heap-owner-tsan
/tmp/aiwn-heap-owner-tsan
```

TSan is clean at this revision. The metadata race once reported for this
harness was fixed in `61cdd324`; the reproducer and evidence are recorded in
[FORMAL_COVERAGE_HANDOFF.md](FORMAL_COVERAGE_HANDOFF.md).

## Concurrent ownership extension

The fixture also synchronizes four pThreads at the start of each of two
waves. In wave one, all four exercise both real heaps through MAlloc, CAlloc,
MSize and Free, across small allocation classes and large page-backed
requests. The main thread joins the owners before checking live payloads,
pairwise nonoverlap and heap accounting. Wave two assigns each retained row
to a different worker. No worker reads a payload owned by another concurrent
worker. Heap destruction follows all joins. One run adds 3,072 allocations
and frees and 48 cross-thread releases. This is valid API use, not a proof
over all schedules, build targets, allocators or BOUNDSCHECK configurations.
