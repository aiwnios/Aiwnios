# Linux E2K guest worker placement

`AIWN_E2K_NUMA=compact` packs logical HolyC cores into the first allowed
NUMA node before using the next one. `spread` takes one CPU from each
populated node in turn before taking a second from any. Both order
by numeric node and CPU IDs. Unset, `off`, or an unrecognized value
keeps the existing inherited Linux placement and guest CPU count.

The startup plan reads the caller's effective affinity and Linux sysfs
node CPU lists. It is not keyed to the four-node E8C2 under test. Missing,
incomplete or conflicting topology falls back to inherited placement.
Sparse masks and CPU IDs above `CPU_SETSIZE` are supported. At most the
existing HolyC limit of 64 logical cores are assigned. Use `taskset` or
a cpuset to restrict the job; the policy only selects CPUs allowed to
the job at startup. During creation Linux still enforces the current
cpuset, including a change after the plan was made.

## Startup and first touch

The bootstrap thread snapshots the original allowed CPUs **before**
pinning core zero. It doesn't collapse `mp_cnt` to an inherited
singleton. An already pinned guest launcher can choose another
originally allowed CPU; a later operator mask on the launcher is
respected. If an affinity request is rejected, the worker can launch
with its inherited mask and receives no node hint.

For a new guest worker, use `pthread_attr_setaffinity_np` before
`pthread_create`. At the start of the worker verify the exact singleton
mask, then run Aiwnios's TLS bootstrap, VFS setup and task/heap
initialization. GUI's host input/render caller stays unpinned. The
synchronous command-line core binds before guest Boot and restores
its former mask if it returns and the operator has not since replaced
the mask. The initial main thread's earlier controller/TLS setup
cannot be moved retroactively. There are no new affinity calls in Yield, FFI, allocation or
ordinary scheduling.

This governs Aiwnios-owned first touches, not every byte the thread
library may touch in its TCB/initial stack during creation. The existing
HolyC `InitCPUs` still clears shared `CCPU` records in Adam; secondary
`SCRoutine` may allocate its task descriptor from Adam's heap before
making its own heaps, hash table and stack. Shared data and HCRT are not
migrated. Neither memory binding nor Linux's automatic NUMA balancing
is changed. The cached internal node/core hints are startup CPU
placement, not proof of page residency, and return -1 for an unplaced
thread. They do not monitor operator retuning after startup.

## Validate placement before timing

An ordinary Linux native control exercises the parser, ordering,
startup attribute and later operator override. It injects rejection
of the affinity-bearing attribute when calling `pthread_create`
(`EINVAL`, `EPERM` and `ENOSYS`), then verifies the retry inherits
the actual launcher mask. `EAGAIN` must not retry. This is coverage
of the failure path, not a change to the host cgroup:

```sh
cc -std=gnu11 -O2 -Wall -Wextra -Werror -pthread -I. \
   tests/backend/e2k/test_numa.c -o /tmp/aiwn-test-numa
/tmp/aiwn-test-numa
```

With a matching custom E2K boot image, validate a representative eight
CPU subset on a physical four-node E8C2:

```sh
python3 -B tests/backend/e2k/check_numa.py "$bin" --hcrt "$hcrt" \
   --cpus 0,1,8,9,16,17,24,25 --results "$results"
```

Those IDs are only an example selection for that physical host. The
test derives the expected order from its local sysfs and locates every
logged logical core. It verifies off/compact/spread and that pinning
core zero did not reduce the worker count. `AIWN_E2K_NUMA_TRACE=1`
is for a separate, untimed startup audit. The test supports an E2K
emulator via `AIWN_TEST_RUNNER` for correctness, never for timing.
A host with a single allowed node naturally has the same compact and
spread order; synthetic tests exercise uneven and sparse multi-node
masks, including high CPU IDs.

The next gate is a real multi-node comparison with the same subset and
boot image, separate clean startup/placement traces and opposite run
orders. Measure each worker's complete useful work and wall tails,
cross-owner allocation traffic, true active GUI frames and SDL
presents; keep Linux CPU/memory policy matched. The placement alone
does not establish an application speedup.

## Verified builds

The Linux host unit passed with ASan/UBSan and with
one- and two-CPU tasksets. The E2K unit and the actual HCRT placement
test passed with LCC 1.29.16 and v5 QEMU. The actual runtime reported
one and two logical cores in all three modes without collapsing the
plan to core zero's singleton. The fresh HCRT from the stock baseline
and the fresh HCRT with NUMA unset were byte-identical, including
`HCRT2.DBG.Z`. The E2K compiler, gateway, and allocator object code
was unchanged.

The exact same candidate then passed the placement audit on a
physical four-node E8C2. Restricted to `0,1,8,9,16,17,24,25` and
with the full allowed `0-31` mask, off, compact, and spread each logged
exactly one startup row per logical guest worker. Off kept all 40
combined workers inherited. Both policies verified all 80 combined
requested singleton affinities across the four nodes. Spread started
on CPUs 0, 8, 16, 24 before repeating any node. The same run passed
the native fallback unit: injected affinity errors inherited the
original mask, and an injected resource failure did not retry.

Exact receipt (Aiwnios baseline `83a7d7f`, AIR `45e72c9d`):

```text
source          2f1600df898c189c120a65226aec4e2d1c8dca3d
test            a3042d991ab0a5b1af78ee5a620773a294b6cf5b
ELF SHA-256     9907de189b2b3ab7765eff3e26e7a56fb9af026ff00fff1da104479371afa4a8
HCRT SHA-256    c865fbd6d708db898ef8f354a26f396bca8c993ae3e6f676e77abb850da09bbe
HCRT DBG SHA-256 d45cc32c308a0e0aaa86bf1185bbea8b01cb3cd6916d2df3ccd75143f9f665b1
```

These are placement and correctness tests. The failure injection is
not a change to the live system's cgroup, and exact CPU affinity does
not verify where guest pages actually reside. No performance measurements were taken in these runs.
