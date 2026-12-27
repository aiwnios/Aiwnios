# Win32 concurrency contract models

Source audited: Aiwnios `221e17f99b2dfdaf70c92c48c914ef4e6623845b`.
This is a finite interleaving model, not verification of the full C executable.
It adds no TLA+ axioms. The normal configuration checks three independently
scheduled protocols in one graph; it does not take their product or prove all
cross-subsystem interactions.

## Scope and implementation mapping

- **Core lifecycle and wake:** `c/platform/multic_win32.inc:169–185, 203–266,
  277–284, 324–339`; `c/multic.c:553–590, 649–654, 685–694`.
  Models one spawned core, child start before or after handle publication,
  one-time argument handoff and release, an affinity setup step (not topology
  or pinning correctness), up to two sleeps, one interrupt transaction, and
  independent wakers. Timer2 and the waitable-timer/timeout fallback share
  the same abstract completion relation, including expiry/delivery races.
  A wake that wins the sleep CAS must have exactly one pending, signaled,
  or consumed event. Calls which only set the one-bit flag may coalesce;
  the property does not demand one wake per call. The normal configuration
  assumes successful OS object creation, eventual interrupt resume, and
  teardown after outstanding operations drain.
- **Debugger:** `c/platform/dbg_win32.inc:79–115, 127–179, 217–310`;
  `c/cque.c:9–23`. Producers append commands and set a shared auto-reset
  hint; a single debugger dequeues FIFO under the mutex. One modeled
  notification per registered slot splits its claim, release publication,
  shared signal and wait. The debugger clears the bit and waits for the
  published code; its slot-specific allow can arrive before the wait and
  remains latched. Fault service uses slot order, not command FIFO. The
  model assumes valid registration and debugger requests, eventual matching
  resumes, and non-recursive faults. It does not model VEH or debugger
  commands with invalid inputs or nested exceptions.
- **Allocator:** `c/platform/mem_win32.inc:94–146`. Models one lock owner,
  low address success versus fallback success or NULL; the low cursor
  must stay unchanged on NULL. It treats allocation/query results
  nondeterministically and abstracts sizes/addresses as monotone units.
  The normal configuration assumes one-time initialization has been
  serialized; an adverse configuration checks that assumption separately.
  It does not prove OS allocation, alignment arithmetic, or memory ordering
  outside the shown critical section.

The bounds are two actors, two per-core sleep attempts and one interrupt, one
fault and one queued command per debugger actor, and one allocation per
allocator actor. Normal termination is explicit, so TLC's default deadlock
check remains enabled. Weak fairness of non-stuttering model progress and
finite clients support `<>Terminal`; no scheduler, timer jitter, or
arbitrary-client starvation guarantee follows from this property.

## Running

Use the [official TLA+ v1.7.4 release](https://github.com/tlaplus/tlaplus/releases/tag/v1.7.4)
(`tla2tools.jar`, GitHub asset ID 184694200). The release metadata did not
publish a digest; the fetched artifact recorded locally was SHA-256
`936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88`
(TLC 2.19, rev 5a47802). No binary is vendored.

```sh
sh tests/specs/aiwn-winmt-check.sh /absolute/path/to/tla2tools.jar /new/log-dir
```

| Configuration | Generated / distinct states | Result |
| --- | ---: | --- |
| Normal, 2 actors | 14,812 / 4,850 | Safety, deadlock and eventual completion checks passed; depth 25 |
| Normal, 3 actors | 654,317 / 146,578 | Same checks passed; depth 29 |
| Init | 5 / 5 | `NoConcurrentInit` violation |
| Context | 40 / 28 | `ContextAvailable` violation |
| Shutdown | 72 / 47 | `CoreDrained` violation |

The 3-actor run changes only `Actors = {1, 2, 3}` in the normal config. Adverse
counts are search prefixes to the first violation, not full state counts.

## Defensive implications

1. **First-use serialization is not enforced by the allocator itself.**
   `c/platform/mem_win32.inc:101–119` touches the shared, non-atomic
   initialization variables before acquiring the lock at 123–125. If calls
   can race on first use, the model's ownership invariant fails and those C
   accesses lack synchronization. Use `INIT_ONCE` or move first-use metadata
   into the protected region, including failure/default handling. This is
   conditional on concurrent first use, not evidence that production boot
   currently reaches it.
2. **The interrupt path needs a valid-context guard.**
   `c/platform/multic_win32.inc:277–284` does not gate use of the context on
   successful suspension and retrieval. Check API results and balance resume
   on every path after successful suspension. This model checks the
   validity prerequisite, not Windows failure rates or runtime reproduction.
3. **Forced shutdown has no drain guarantee.**
   The normal core proof uses quiescent retirement. `__ShutdownCore` calls
   `TerminateThread` at `c/platform/multic_win32.inc:336–339` without that
   condition. Cooperative stop, join and only then release of owned
   resources would implement the modeled contract. The adverse model shows
   a protocol can be left unfinished, not that any handle or memory is
   currently freed early. No use-after-free is established.
