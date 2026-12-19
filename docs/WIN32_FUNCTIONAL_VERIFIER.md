# Win32 waitable-object functional verifier

Run `scripts/verify-models.sh --win32-mt-only` on Linux with Clang. The normal
real-code suite runs the same target under ASan+UBSan (non-recovering) and TSan.
Both must exit successfully; a failing instrumented run is not skipped.

The harness compiles the same implementation fragments as the Windows
runtime, not a second implementation of its state machines. At the OS
boundary it substitutes POSIX waitable objects: latched auto-reset events,
one-shot relative timers, wait-any lowest index selection, and a queue mutex.
Locked bit operations use sequentially consistent test-and-set/reset operations
visible to TSan. The real debugger FIFO uses the runtime queue operations.

Each of the Timer2 and WaitableTimer modes exercises four sleeping workers,
one waker, and one FIFO consumer. Together they check 20,160 ordinary sleeps
and message handoffs, including 2,520 timer expiries, per-producer FIFO order
and that a wake event cannot carry over to the next sleep. A separate control
forces one ordinary read/write allocation to fail at the OS boundary and
checks the next allocation succeeds.

This does not test native Windows timing, borrowed or suspended thread
contexts, SEH fault/resume delivery, the low-32 address scan, executable
memory, or process-wide memory policy. Those depend on the real platform.

## Win64 API verification (MinGW)

Build the standalone smoke without SDL or Aiwnios HCRT bootstrap:

```sh
x86_64-w64-mingw32-gcc -std=gnu11 -O2 -Wall -Wextra -Werror -Ic \
  tests/mc/win32_native_api.c c/cque.c -lntdll -o win32-native-api.exe
```

On Windows x64, run the resulting `win32-native-api.exe` from PowerShell
and check exit code 0 and `WIN32_NATIVE_API_PASS`. The console reports how
many workers used Timer2; on a system where Timer2 is expected, check that
the default run reports four. The forced-fallback run must report zero.
For an independent compatibility-only run on Linux, use a fresh Wine
prefix:

```sh
export WINEPREFIX="$(mktemp -d)"
WINEDEBUG=-all WINEDLLOVERRIDES='mscoree,mshtml=' wineboot -u
WINEDEBUG=-all timeout 60s wine ./win32-native-api.exe
wineserver -k
```

Unlike the Linux sanitizer shim, this executable calls the real Win64 API
surface for threads, mutexes, events, timers and read/write virtual memory.
It compiles the production timer probe, sleep/wake, debugger mailbox/thread
registration and chunk allocation code. The run exercises a signaled timer
handle, two cohorts of four worker registrations and distinct page-backed
allocations, 48 ordered FIFO work replies, 24 timer-only sleep requests,
explicit wake consumption, and a cooperative fixture stop/join before
releasing owned handles. It does not install debugger exception handlers,
call `InteruptCore` or `__ShutdownCore`, sample other threads, attempt
low-address allocations or execute from the tested mappings. The native
runtime still lacks a slot-retirement API; fixture cleanup after all joins
is not evidence that production retires debugger slots or stops cores
cooperatively.

For the live guest/runtime compatibility smoke, stage clean `Src`, `God`,
and `Doc` alongside a copy of `tests/mc/win32_worker_smoke.HC`.
Regenerate the Win64 HCRT with the Win64 Aiwnios build and ordinary `-db`
bootstrap in this staging directory. Then run Aiwnios with
`-c -t <stage> win32_worker_smoke.HC`; a working four-core setup reports
`WIN32_CORE_SMOKE_PASS:4 cores,32 jobs,total=1104`. Two or three available
cores are also valid, with the job count and checksum computed per batch.
This fixture only submits normal guest work, yields, sleeps, waits for job
results, and exits; it does not enter the debugger or exercise faults.
