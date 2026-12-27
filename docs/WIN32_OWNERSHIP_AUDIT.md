# Win32 API failure and ownership audit

Salvaged from `archive/chopped-aiwn-win32-vfs-defensive-20261218` and reconciled
with Aiwnios `f253040d`. On this revision the native Win32 VFS is in `c/fs.c`
(VFsDirInfo/VFsFileInfo); there is no `c/platform/fs_win32.inc`. Win32 platform
code is split into fragments under `c/platform/` so the same implementations
compile against both the Win64 API and Linux waitable-object shims.

## Already landed on main

- **Fallback directory enumeration** (`c/fs.c`, `VFsDirInfo`). The
  `FindFirstFileA` record is processed before `FindNextFileA`, and the `.`
  entry and its metadata are synthesized only if absent. Landed with the
  `NtQueryDirectoryFile` VFsDirInfo batch fast-path (`9dca1abd`) and the root
  dot-mtime parity fix (`dabe6fb7`).
- **Allocator configuration** (`c/platform/mem_win32_chunk.inc`, included by
  `c/platform/mem_win32.inc`). Chunk allocation granularity and ASLR fallback
  policy are published through `InitOnceExecuteOnce`, and a failed mitigation
  query uses the existing top-down fallback. Landed as `30a33f28`.
- **Yield interrupt context** (`c/platform/multic_win32.inc`, `InteruptCore`).
  The core index and thread handle are validated before suspension, a failed
  `SuspendThread` returns without touching the thread, a failed
  `GetThreadContext` leaves the suspended thread's execution unchanged, and
  every successful suspension is balanced by `ResumeThread`. Landed as
  `968dbe7f`.

## Fixed in this merge

- **Core startup** (`c/platform/multic_win32.inc`, `SpawnCore` and
  `WinCoreEntry`). Check the `calloc` of startup state and use a typed Win32
  thread entry. Publish the alternate stack before `CreateThread` can run the
  child. On `CreateThread` failure, release the alternate stack and startup
  state, report the error, and exit rather than returning from a void API:
  `Src/FULL_PACKAGE.HC` waits for the child to become ready. Only the child
  owns the startup state after a successful creation. The
  [CreateThread API contract](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createthread)
  permits the child to start before the function returns.
- **Debugger slot publication** (`c/platform/dbg_win32_slot_watch.inc`,
  `c/platform/dbg_win32_slot_find.inc`). Handle failed or abandoned mutex
  acquisition without touching the slot table. Acquire both owned handles
  before publishing the slot, and release the temporary thread duplicate if
  event creation fails. Publish `active_threads[slot]` with a release store
  and scan/lookup it with acquire loads so the initialized identifier and
  resume event are visible together. This does not add slot retirement or
  reuse.

## Follow-up outside this merge

- `c/fs.c:480,759,958,1340`: on `STATUS_PENDING`, validate completion before
  consuming the I/O result. These handles request synchronous operation; if an
  asynchronous fallback is kept, define ownership of the I/O status block and
  buffer through confirmed completion or cancellation before adding an early
  return. A failed wait alone is not proof the request stopped. No abnormal
  kernel behavior or reparse traversal was tested here.
- `c/platform/multic_win32.inc` (`MPSetProfilerInt` shutdown): the profiler
  shutdown path attempts to rearm the only waitable object, ignores rearm
  failure, and waits with its control lock held. Prefer a separate stop event,
  signal that under a small synchronization boundary, and establish that
  sampling ended before closing the timer. The sampler does not currently
  acquire this control lock, so the source does not establish a lock cycle.
  Suspending a thread nevertheless does not grant ownership of locks it
  holds. Review callback lifetime, cross-core publication and cooperative
  shutdown independently.
- `c/platform/dbg_win32_slot_watch.inc`, `c/platform/dbg_win32.inc`:
  debugger slots and their handles have no removal path in this source. Treat
  them as process lifetime until explicit retirement can synchronize competing
  users. Do not close a published pair in just one reader or thread-exit path.
- `c/platform/multic_win32.inc` (`__ShutdownCore`): forced termination has no
  protocol drain guarantee. The separate model at `tests/specs/AiwnWinMt.md`
  describes the quiescence assumption, not a confirmed native-Windows failure.

## Verification limits

Win64 MinGW GCC 16.2.0 COFF builds and the standalone Wine PE smokes passed for
the core-startup, debugger-mailbox/slot, timer/sleep/wake, chunk-allocation and
VFS paths. Build `tests/win32_vfs_smoke.c` with
`x86_64-w64-mingw32-gcc -std=gnu11 -O2 -Ic tests/win32_vfs_smoke.c -o
win32_vfs_smoke.exe`; supply a scratch Windows directory containing a
three-byte `alpha.txt` and `beta.txt`, and run separately with `native` and
`fallback` as the second argument. Build `tests/mc/mc_win32_mt.c` on Linux
through `scripts/verify-models.sh --win32-mt-only`. Full native Windows
bootstrap, debugger exception recovery, timer/interrupt interleavings, and
fault-injection were not run.
