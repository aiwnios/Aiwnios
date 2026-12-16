# e2k guest calls, tasks and the native boundary

HolyC uses a software stack. A call to another HolyC function changes the
guest PC and, when needed, the software FP and SP. It does **not** make a
hardware call, rotate the native window or ask Linux to save a context.
An ordinary LCC call is still necessary when crossing into C. That is where
the native ABI starts, not a rule for how the guest must execute.

```mermaid
flowchart LR
  C[Native caller] -->|native call| G[Gateway]
  G -->|CT| H[HolyC on software stack]
  H -->|CT| H
  H -->|CT| T[Import thunk]
  T -->|LCC call| F[C function]
  F -->|normal return| T
  F -->|optional callback| N[New gateway and independent stack]
  N -->|normal return| F
  T -->|restore globals and CT| H
  H -->|CT to leave| G
  G -->|native return| C
```

## Public contract between the emitter and gateway

The source of truth for offsets and registers is
[`e2k_bridge.h`](../vendor/air/src/e2k_bridge.h). Assembly offsets have C
layout assertions in [`e2k_bridge.c`](../vendor/air/src/e2k_bridge.c).

| State | Invariant |
|---|---|
| `r0..7`, `r9` | First eight scalar words, then a pointer to argument 8 (zero-based) if present. Doubles travel as unmodified bits. `r0` is the result. |
| `r8` | Next guest PC. A leaf may retain it. A materialized frame stores it at `[FP+8]`. |
| `r10` | Current native activation's `AirE2kEntry *`. No guest function replaces this anchor. |
| `r11`, `r12` | Guest FP, downward-growing 16-byte-aligned SP. `[FP]` links to the caller's FP. The C data stack is separate. |
| `r13..15` | Lowering/transfer scratch. The import gate receives the native target in `r13` and a void-result flag in `r15`. |
| `r16+` | Allocator pool, caller-clobbered. `r16..23` carry the native arguments at a C crossing. Only live-through values need caller saves. |
| `g16`, `g17` | Current HolyC Fs and Gs **values**. The C thread owns authoritative shadows. `g12` and Linux TLS `g13` are untouched. |

The emitter sets the required window size and based-register mapping on
entry and after calls. A continuation must not depend on the size selected
by its callee. Window and base fields count **pairs**; `wsz=12,wbs=8`
means that the host callee inherits four pairs after the first 16 registers.
This is a fixed native crossing, not fixed register slots per guest call.

[`e2k_gateway.S`](../vendor/air/src/e2k_gateway.S) reserves one 64-byte
native outgoing area per activation. The import gate publishes the guest
PC/SP/FP, narrows the window, calls C and prepares a fresh CTPR on return.
It reloads Fs/Gs from the current host shadows, not the pre-call values:
`SetFs`, a callback or a syscall may have changed them. A void native result
is ignored because it may carry a diagnostic tag. The gateway is page-aligned,
including its indirect targets and post-call continuations within the safe
prefix. Generated thunks also require safe code-heap entry addresses.

[`e2k_thunk.c`](../vendor/air/src/e2k_thunk.c) handles fixed imports of
zero through eight scalar words, either raw LCC arguments or a single
`int64_t *` for Aiwnios's `STK_*` wrappers. HolyC `CallArgs` is a guest tail
transfer and supports more than eight arguments. Native C variadics, larger
native signatures and by-value aggregates need separate ABI lowering; do
not treat them as equivalent to a HolyC argument vector.

## Continuations and lifetime

[`e2k_runtime.c`](../c/e2k_runtime.c) caches one guarded 8 MiB mapping per
thread and simultaneous native entry depth. The mapping can be reused, but
a new native activation always has a new scope. The shadow frame walk uses
only the current guest stack bounds, stops at the leave PC and rejects
non-increasing FP links. It never follows a Linux chain-stack cursor.

* **Exception or ordinary SetJmp.** Save `{pc, sp, fp, scope, stack_hi}`
  by value. [`KExcept.HC`](../Src/KExcept.HC) copies the pad and frees the
  original handler before jumping. A pointer back into that pad would
  dangle. Save returns 0; a resumed call returns 1. The scheduler has
  already selected Fs/Gs, so they are not restored from the exception pad.
* **Nested callback.** A jump to a live ancestor copies the continuation
  into the thread's pending slot. Every intervening gateway and C caller
  returns normally. Only the matching live owner consumes it. A missing
  owner is an error; a callback cannot resurrect a retired C frame. A
  recoverable import that calls `AiwnE2kTryThrow` must return immediately
  when it succeeds. Fatal parser/allocator paths still cannot continue.
* **Task.** [`Sched.HC`](../Src/Sched.HC) uses distinct task operations.
  The task save also records a thread-lifetime ID and Fs. Restore checks
  both, the aligned PC/SP/FP and the current stack interval. A thread's
  native-entry guest mapping is valid only for its original activation.
  A separately allocated [task stack](../Src/KTask.HC) receives a logical
  scope on first entry. It can later resume on the same thread from a new
  root activation, retaining its own live exception pads. Never attach a
  detached task to an arbitrary callback. The return from the restore
  import is a normal C return before the guest transfer.
* **Interrupt or shutdown.** Peers publish request bits. A native-return
  safepoint checks pending transfers first and the host hook consumes events
  atomically. A recursion guard prevents callbacks from polling their own
  pending work. Stop retires native frames normally, without `pthread_exit`
  or cancellation. A guest loop that never reaches a safepoint is not
  asynchronously preempted by this mechanism.

The distinction between roots and detached stacks is observable. The
loader executes consecutive `IET_MAIN` bodies via independent C activations.
A task started by one can yield and resume in the next. Comparing only the
native scope rejects this valid transfer; accepting a matching stack address
alone revives stale frames. Neither is correct.

## Reproduction and limits of the evidence

From the repository root, with an absolute path to the just-built e2k
executable in `BIN` and native MCST tools on PATH:

```sh
E2K_AS=as E2K_LD=ld E2K_QEMU=native vendor/air/tests/run_e2k_gateway.sh
CC=lcc AIWN_BINARY="$BIN" tests/backend/e2k/test_gateway.sh
python3 -B tests/backend/e2k/test_audit_context.py
python3 tests/backend/e2k/audit_context.py "$BIN"
```

The [HolyC fixture](../tests/backend/e2k/gateway.HC) starts a separate
stack, suspends inside a live exception region, copies the pad and erases
the original, switches back twice and jumps through 32 recursive calls.
It checks ten arguments both directly and through `CallArgs`, caller PCs,
preserved locals and the selected Fs/Gs. A negative control changing the
final phase expectation from 2 to 3 must exit 95. This fixture passed on
native E8C2 v5 and MCST QEMU. The [C test](../tests/backend/e2k/test_gateway.c)
also allocates, executes and frees 768 imports, exercises nested callbacks
on two threads and checks the code heap returns to its starting usage.

For an ordinary **native** syscall trace, use an empty working directory.
Do not substitute host strace around QEMU:

```sh
R=$PWD
work=$(mktemp -d)
(cd "$work" && AIWN_BOOT_OVERRIDE="$(cat "$R/tests/backend/e2k/gateway.HC")" \
  SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy AIWN_BLOCK_STRICT=1 \
  strace -f -n -o trace "$BIN" -db)
python3 tests/backend/e2k/audit_context.py --strace "$work/trace" "$BIN"
```

On a cross host, `QEMU_SRC` is the source tree matching **MCST QEMU
linux-user 11**, built with plugins; `RUNNER` supplies the e2k loader and
libraries. The optional [plugin](../tests/backend/e2k/context_plugin.c)
records target syscall IDs before dispatch, including unsupported ones.
It records no buffers or pointers.

```sh
R=$PWD
work=$(mktemp -d)
cc -std=c11 -O2 -fPIC -shared $(pkg-config --cflags glib-2.0) \
  -I"$QEMU_SRC/include/plugins" tests/backend/e2k/context_plugin.c -o "$work/audit.so"
(cd "$work" && AIWN_BOOT_OVERRIDE="$(cat "$R/tests/backend/e2k/gateway.HC")" \
  SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy AIWN_BLOCK_STRICT=1 \
  "$RUNNER" -plugin "$work/audit.so" "$BIN" -db 2>audit.log)
python3 tests/backend/e2k/audit_context.py --prefix "$E2K_PREFIX" \
  --plugin "$work/audit.log" "$BIN"
```

`E2K_PREFIX` is the path prefix before `nm` and `objdump`, including a final
dash where applicable. These are three different checks:

1. The [static audit](../tests/backend/e2k/audit_context.py) examines the
   unstripped e2k64 dynamic main ELF. It rejects native context, jump and unwind
   APIs, explicit `sdisp`, direct chain/procedure-register access and
   unexpected gateway call/return sites. It does not inspect all DSOs or
   the contents of future JIT buffers.
2. Native strace covers the observed kernel path. MCST Linux e2k64
   `asm/unistd.h` assigns ordinary IDs 226/227/230 to jump helpers,
   252–254 to backtrace and hardware-stack operations and 369–372 to the
   context family. The audit also rejects `el_binary` (260) and permits only
   instruction cache flush (8) for `e2k_syswork` (228). Run the program under
   `strace -f -n -o` from its start. The checker pairs unfinished and resumed
   calls by TID, number and name, then reconciles successful thread/process
   creation with the observed TIDs and their exit markers. One thread's
   clean exit cannot certify a truncated trace of another.
   The native E8C2 gateway fixture at Aiwnios `aaed962` / AIR `4b552548`
   had 150 ordinary syscalls, 34 distinct, zero forbidden; the matching
   1,136-byte gateway had two native call sites and three return sites.
3. The plugin checks emulated ordinary syscalls only. A representative
   stage-0 run under MCST QEMU 11.0.1 reported 140 calls, 29 distinct, zero
   forbidden. Full HCRT compilation reported 13,862 calls, 30 distinct,
   zero forbidden. These counts are observations, not acceptance thresholds.
   Neither ordinary trace certifies fast-entry handling: fast 4/5 denote
   getcontext/set-return whereas ordinary 4/5 are write/open. Do not mix
   numbering spaces. No guest context path emits a fast or ordinary trap.

### A passing picture is not a clean trace

A dynamic X11 build displayed both reference raster frames exactly, yet
the ordinary syscall trace on E8C2 showed **43** `e2k_longjmp2` calls.
The [SDL-only control](../tests/backend/e2k/test_x11_context.c) reproduces
them without a guest, compiler or gateway. SDL 2.32.10 probes the wrong
DSO first for 17 Xext symbols, with a second lookup for each alternate
name. Hiding the pointer as Aiwnios does causes libX11 1.8.14 to try
`libXcursor.so.1`, `libXcursor.so` and `libXcursor`. Failed lookups
unwind inside the dynamic loader. Disabling only SDL's Xcursor option
does not disable Xlib's own loader.

The SDL-only control under LCC 1.31.05 and MCST QEMU 11, with the
cursor hidden in every case, isolates both sources independently:

| SDL X11 linkage | Xlib loadable Xcursor | Ordinary `e2k_longjmp2` calls |
|---|---|---:|
| Dynamic lookup | Enabled | 43 |
| Dynamic lookup | Disabled | 34 |
| Direct | Enabled | 9 |
| Direct | Disabled | 0 |

The final combination also passed on **native E8C2** with LCC 1.29.16:
the control initialized a window, hid the cursor, presented a frame and
quit with 1,036 ordinary syscalls, 41 distinct, zero forbidden. This
dependency-only check does not exercise the guest.

Build SDL with `SDL_X11_SHARED=OFF` for direct X11 references, and
libX11 with `--disable-loadable-xcursor --disable-loadable-i18n`. Verify
the **loaded** Xlib too; a matching header does not select a runtime DSO.
With `SDL` and `X` the two install prefixes and an isolated X display:

```sh
lcc -O2 -I"$SDL/include/SDL2" tests/backend/e2k/test_x11_context.c \
  "$SDL/lib/libSDL2.a" -L"$X/lib" -Wl,-rpath-link,"$X/lib" \
  -lXext -lX11 -ldl -lm -pthread -lrt -o x11-context
SDL_VIDEODRIVER=x11 LD_LIBRARY_PATH="$X/lib" \
  strace -f -n -o x11.trace ./x11-context
python3 tests/backend/e2k/audit_context.py --trace-only --strace x11.trace
```

`--trace-only` deliberately skips the main-ELF check for this dependency
control, which has no gateway. Pass `--keep-cursor` to the control to
separate SDL initialization from the Xlib cursor lookup. Recheck the
actual Aiwnios raster binary **with** its ELF after any dependency change.

With both dependency fixes, the **full Aiwnios X11 raster workload**
passed the original and recolored frames on E8C2: zero differing pixels
out of 307,200 in each. The matching main ELF had a 1,136-byte gateway,
two native calls and three native returns, with no direct chain access or
traps. Native strace observed 12,726 ordinary syscalls, 61 distinct and
zero forbidden. The separately linked LCC v3/QEMU run matched the same
two frame hashes with 25,145 ordinary syscalls, 57 distinct and zero
forbidden. The totals depend on scheduling and the host runtime; the
acceptance criteria are exact pixels and a zero forbidden count.

## Instrumented build

Configure with `-DAIR_E2K_PROFILE=ON`; recompile the C emitter, runtime and
assembly together. The default omits the counters and extra sample call.
Before an import, the diagnostic build grows the window to 16 pairs and
uses a single `wbs=12` sample call above the import arguments, then shrinks
again before the real `wbs=8` crossing. Sampling **before** the import
includes terminating calls and avoids walking a retired stack.

Each `e2k-bridge` stderr line describes one reporting thread, not a process
total. `ffi_depth` counts materialized software frames **at imports**;
`32+` combines deeper walks. `ffi_stack_max` measures peak bytes at those
samples; `active_peak` is simultaneous native activations. `saves` includes
task saves, `jumps` counts direct guest LongJmp entries and `transfers`
counts restore attempts including propagation through intermediate gates.
`incomplete`, `stale` and `rejected` deserve investigation. Terminating a
process abruptly can prevent other threads from reporting.

With profiling and the experimental linkage bypass both enabled, the
composed HolyC fixture produced 37 imports, 34 maximum sampled frames,
6,448 maximum sampled bytes, four task switches, one fresh task, one
rebind and one direct exception jump. No walk was incomplete or stale.
This is a correctness observation under emulation, **not** a speed claim.
See [linkage experiments](E2K_LINKAGE_EXPERIMENTS.md) for alternatives,
register pressure and controlled native measurements, and
[the port notes](E2K_PORT.md) for the full build and workload matrix.
