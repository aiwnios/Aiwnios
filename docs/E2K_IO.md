# Elbrus virtual file I/O

On E8C2, fixed descriptors cut the measured write/size/read loop from six
`io_uring_enter` calls to three. This is a submission count, **not** a
claim that the ring beats synchronous POSIX for every workload.

## What runs on the ring

The [VFS](../c/fs.c) enables the [Linux UAPI backend](../c/platform/fs_uring.inc)
by default on e2k. Each host thread owns a 256-byte-aligned queue state and
waits for its batch before returning to HolyC. The kernel never retains
a guest buffer after the import returns. No liburing or SQPOLL is needed.
A failed capability probe selects consolidated POSIX I/O for that thread.
If only the fixed slot is unavailable, ordinary ring operations still work.

- `VFsFileInfo` gets type, size and mtime together. `VFsDirInfo` batches up
  to 64 relative lookups and stores each result with the returned list,
  so a nested [HolyC scan](../Src/FileSysVirt.HC) cannot overwrite it.
- A fixed slot lets the kernel chain open, transfer and close. A size from
  a previous lookup is only a hint. For a hinted read up to 16 MiB, a
  second read checks for EOF on the same descriptor. On shrink, growth
  or error, discard the speculative result and size a new descriptor.
  This prevents splicing two generations across a rename.
- Retry private whole-file writes at explicit offsets. A short ring write
  under `RLIMIT_FSIZE` can leave the file position unchanged. Retrying at
  the current position overwrote the committed prefix in a regression test.
  The block API reports a short transfer as false. A cancelled close must
  release the fixed slot, never close the same-numbered process descriptor.
- Truncation is explicit: `aiwn_host_write_file_impl(..., bool trunc)`
  passes `trunc=true` for `AiwnHostWriteFile()` (LTO/runtime file writes)
  and `trunc=false` for `VFsFileWrite()` so HolyC/write preserves trailing
  bytes (`AiwnIoDirectEx(..., bool trunc)` sets `O_TRUNC` only when
  requested).
- Directory enumeration, seek and truncate still use POSIX. Ring sockets
  are opt-in. Readiness polls and timed UDP receive keep their original
  synchronous semantics.

## Native checks

E8C2 v5, Linux 6.1.0-1.13-e8c2, LCC 1.29.16: SQ 64, CQ 128, features
`0x1fff`, `direct=1`. The [standalone test](../tests/backend/e2k/test_uring.c)
counted only the loops below, excluding setup and cleanup. All checksums
matched and these measured loops had zero cancellations.

| Work | Enter calls | Completions | Largest batch |
| --- | ---: | ---: | ---: |
| 1,000 × 4 KiB write, size, hinted read | 3,000 | 8,000 | 4 |
| 1,000 metadata lookups | 1,000 | 1,000 | 1 |
| 128 scans of 32 files plus `.` and `..` | 128 | 4,352 | 34 |
| 1,000 optional Unix socketpair exchanges | 4,000 | 6,000 | 2 |

These counts exclude ordinary syscalls such as `getdents64` and
`socketpair`. The earlier ordinary-descriptor ring took 6,000 enters for
the same file loop and was slower than POSIX there. Concurrent builds
make the timings unsuitable for a definitive latency comparison. MCST
QEMU user 11.0.1 returned ENOSYS, so its successful runs test fallback only.

```sh
CC=lcc tests/backend/e2k/test_uring.sh --require  # fail if no active ring
CC=lcc tests/backend/e2k/test_uring.sh --counts
CC=lcc AIWN_IO_URING_FIXED=0 tests/backend/e2k/test_uring.sh --counts
CC=lcc tests/backend/e2k/test_uring.sh --bench    # no strace overhead
```

Set `AIWN_TEST_SOCKETS=1` for TCP/UDP loopback and Unix socketpair tests.
For [uring_vfs.HC](../tests/backend/e2k/uring_vfs.HC),
[uring_stale.HC](../tests/backend/e2k/uring_stale.HC) and
[uring_throw.HC](../tests/backend/e2k/uring_throw.HC), give the harness a
matching executable and boot directory. It copies `HCRT2.BIN` to a private
drive and checks the guest's exit code, diagnostics, backend and marker.

```sh
CC=lcc AIWN_TEST_BINARY="$BIN" AIWN_TEST_BOOT="$BOOT" \
  tests/backend/e2k/test_uring.sh --require
```

With a cross compiler, set `AIWN_TEST_ARCH=e2k` and `AIWN_TEST_RUNNER` to
the QEMU wrapper. Only an unflagged run with `AIWN_TEST_ALLOW_ENOSYS=1`
accepts the emulator's ENOSYS fallback for guest tests. For manual checks,
`AIWN_IO_URING=trace` reports the backend; `AIWN_IO_URING=off` forces POSIX.

On E8C2 the default ring passed `URING_STALE_PASS`: missing file, 10 bytes
truncated to 3, growth back to 10, empty file, then deletion. Both ring
and POSIX runs printed `URING_THROW_PASS` after two failed directory writes
each raised a recoverable `OpenFile` exception and the guest resumed.
