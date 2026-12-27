# BSD code-pair ownership and POSIX quiescence contracts

Source surveyed: Aiwnios `9a3c42a`. These are bounded contract models, not
refinement proofs of the C code, kernel mappings, memory model, or signal
handlers. They verify ordinary ownership and shutdown under defined usage.
No runtime behavior is changed.

## Code-pair model

The two aliases have distinct fixed roles at model publication: writable,
non-executable and executable, non-writable. The model checks that both
committed indexes represent the same phase, cache entries do not outlive
registration, a failed allocation publishes neither alias, and both
mappings remain owned while admitted users finish. The allocator may
stop after either mapping or after pair/index reservation fails. An
indexed pair can be looked up through a cache hit or miss; the cache flag
does not by itself grant ownership. A **lease is an explicit contract
abstraction**, not a reference counter known to exist in the source.

Source mapping: `c/platform/mem_bsd_wx.inc:113–129, 131–266` (validated
cache metadata); `679–702` (reserve then commit both indexes); `716–781`
(lookups and removal); `788–851` (alias creation, failure cleanup and
release). Registration/removal are atomic at the model boundary. The
shape of the B-trees and CPU ordering are not modeled. Pair identity is not
recycled; address reuse and sequence wraparound are not covered. The model
does not validate actual page permissions or call platform memory APIs.

## Worker quiescence model

A worker launch transfers startup storage exactly once, or returns it
on failure. Target readiness is not the same as starting the thread.
The model checks coalesced wake/interrupt notification, signal handler
completion, closing admission before joining, and release of the target
after joining. The futex-side model permits wake before sleep, a wake
while arming/blocked, and ordinary timeout or interrupted wait. A wake is a
hint to re-poll; it is not one claimed work item per call. Closure can
settle a wake after callers have stopped posting.

Source mapping: `c/platform/multic_posix.inc:7–31, 41–77` (delivery and
callback); `89–92, 137–155` (exit and creation); `314–379` (futex
protocol and shutdown); `c/multic.c:649–654, 685–694` (worker startup
consumes the handoff). The POSIX model assumes non-reentrant logical
notification at its boundary and a cooperative, quiescent close. It
does not prove async-signal-safety of arbitrary callbacks, safe forced
exit from a signal handler, POSIX API error behavior, or live worker
identity reuse. It does not cover the separate macOS condition-variable
path, profiling handlers, W^X/POSIX cross-products, or E2K.

## Results

TLC2 2.19, official TLA+ v1.7.4 jar (SHA-256
`936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88`).
The code-pair model uses two allocation lifetimes with at most one lease
attempt per client per pair. The POSIX model uses one worker, at most
two sleeps, and one wake plus one interrupt submission per client.
Both use restricted weak fairness to test eventual completion; neither
claims that OS scheduling is fair. Cache churn does not count as progress
toward retirement. TLC's default deadlock check remains enabled.

| Mode | Clients | Generated | Distinct | Maximum depth |
| --- | ---: | ---: | ---: | ---: |
| BSD ownership | 2 | 10,126 | 2,500 | 19 |
| BSD ownership | 3 | 119,890 | 24,336 | 23 |
| POSIX quiescence | 2 | 4,633 | 1,948 | 19 |
| POSIX quiescence | 3 | 49,165 | 17,500 | 21 |

All configured safety and eventual-completion checks passed. To reproduce:

```sh
sh tests/specs/aiwn-bsd-posix-ownership-check.sh /absolute/tla2tools.jar /new/log-dir
```

## Defensive follow-ups

- Confirm lease/quiescence ownership for every caller before unmapping.
  A coherent seqlock lookup supplies consistent metadata, not protection
  against lifetime end. Keep registration lifetime and mapping lifetime
  separate in API documentation and runtime assertions.
- Make the legacy `AddMemPair` path propagate insertion failure to its
  caller (`mem_bsd_wx.inc:705–706, 1023, 1210`), as the checked
  `AiwnMapCodePair` path already does. Require that a release receives the
  registered mapping owner/base, rather than silently accepting a borrowed
  interior address.
- Keep signal handlers to a safe notification mechanism and process guest
  callbacks at a worker safe point. Explicitly close admission and drain
  in-flight notifications before join. Check `pthread_create` and only
  transfer startup arguments on success. These are contract boundaries,
  not verified runtime fixes.
