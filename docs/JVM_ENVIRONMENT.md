# The Java platform for Aiwnios

`GuestEnvironment` owns the drive and
console services, one indexed 640 × 480 display and input queue, and the
typed `ProgramLinker` namespace. The embedding scheduler owns the guest
heap and enters an environment scope around calls on each HolyC task.
No host filesystem or browser profile is mounted implicitly.

- The drive layer follows the native guest import conventions, with an
  explicit writable mount that survives restart and a read-only source
  mount when desired. See [filesystem and clocks](JVM_HOST_IO.md).
- [Display and input](JVM_VIDEO_HOST.md) share the SDL colour and event
  conventions and run headless or through Swing. Events are queued by the
  host and drained by the guest thread, not delivered inside UI callbacks.
- [The JVM program linker](JVM_PROGRAM_LINKER.md) publishes managed
  symbols, resolves typed imports, and invalidates retired tokens.
  Platform symbols are published before guests resolve imports.
- Synchronous Java host imports can borrow explicit word arguments from
  live guest frames. The emitter retains normal escape checks; the host
  copies only validated bytes while the owning thread's frame is active.
  The trust opt-in is the hexadecimal bit mask after a descriptor, for
  example `VFsFRead=aiwnios/runtime/GuestHostIO.read:(JJ)J@2`. It marks
  argument index 1. Do not retain, publish or return the borrowed address.

The combined oracle in `tests/backend/jvm/host_io.py` runs actual emitted
HolyC against one environment and checks console and file I/O, on-frame
buffer access, named display imports, a framebuffer snapshot, and
managed keyboard dispatch. The existing ordered boot, display and
live-compiler probes remain independent cross-checks.

## Bind a host service

The [environment manifest](../runtime/jvm/boot/prompt/hcrt_environment.tsv)
classifies each reserved symbol as provided by the host, required from the
host, or outside this JVM profile. All three dispositions exclude the
native HolyC body from JVM image emission. A row is not a binding:
[the packager](../tools/jvm/auto_hcrt.py) checks the manifest against the
captured symbols and rejects any reserved name in the projected
`hcrt-kernel.tsv` index.

A projected body such as `Noise` can still call `Spawn`. The image
records the call as a host import. [BoundedLinks](../runtime/jvm/boot/prompt/BoundedLinks.java)
turns the import into a dynamic JVM call site. The call resolves against
the running session's typed bindings in
[PromptHost](../runtime/jvm/boot/prompt/PromptHost.java), the same
bindings available to live HolyC code. Calls between ordinary emitted
methods can stay direct. Reserving `Spawn`, `Sleep`, `SleepUntil` and
`Exit` keeps those decisions with the JVM scheduler even when the caller
was compiled at build time.

## Run and retire a task

When an in-game collision calls [`Noise`](../Src/ASnd.HC), its HolyC
body allocates a sound envelope and calls `Spawn` with
`SoundEffectTask` and the envelope pointer. The desktop does not run
native context-switching code. A direct call to native-style HolyC
`Spawn` could link a `CTask` without registering a worker. That left
Varoom's `Noise` task in the guest lists after shutdown. The managed
path tracks both the `CTask` and its worker:

1. **Check the entry.** `Spawn` accepts a live HolyC `U0` entry with one
   word argument, including a supported pointer. The projected entry has
   a typed token in the current session. A pointer payload must name live
   storage of sufficient size. A worker can make a nested projected
   `Spawn` only while running a job owned by that session.
2. **Link and run.** [HcrtDynamicSpawn](../runtime/jvm/boot/HcrtDynamicSpawn.java)
   initializes and links the `CTask` using guest helpers, then registers
   its Java worker with [GuestScheduler](../runtime/jvm/aiwnios/runtime/GuestScheduler.java).
   The worker enters with its own `Fs`, CPU context and inherited drive
   state. A child can request a supported CPU lane; `Sleep` and
   `SleepUntil` park the worker rather than the whole desktop.
3. **Finish and reap.** On completion or managed cancellation,
   [the host](../runtime/jvm/boot/HcrtGraphics.java) clears and invokes
   `Fs->task_end_cb` while the worker's context is still active, then
   releases its speaker claim. The stock sound hook frees the envelope
   and lowers `music.mute`. Waiting teardown stops the parent worker
   before walking descendants, then unlinks the tasks and releases their
   heap resources. Session close retires application tasks before
   revoking their code and literals.

The desktop's `Kill` can stop tracked application children from their
parent, launcher or Adam. Native break-only mode is unsupported.
The desktop's settings route for `Suspend` updates guest task state
and the managed scheduler; it does not establish parity for arbitrary
projected callers. A zero-argument task entry such as
[`CurSongTask`](../Src/ASnd.HC#L306) is not covered by the one-word
`Spawn` route. A no-argument *end hook* is a separate call.

[The shell sound probe](TASKS.md#jvm-verification-snapshot) exercises a
finite `Noise`, a cancelled `Sweep` and a parent/child teardown. It
does not exercise the whole native scheduler or music player.

## Virtual boot disk

The Java boot disk supplies the virtual branches of `BlkDevsInitAll`,
`DskChg`, `HomeSet` and `Cd` for the JVM's KMain path. It allocates the real
guest drive tables in the guest heap; offsets, signatures and constants come
from an AIR-emitted HolyC layout method. Its mounted directories are exactly
those exposed to `VFs`; the guest's current drive and directory are updated
along with that view. It neither probes physical drives nor emulates RedSea.
The host I/O oracle now checks setup and directory switching through
AIR-emitted HolyC against persistent and read-only mounts.

For a terminal frontend, pass its input and output streams to the
`GuestEnvironment` constructor. The `CmdLineGetStr` import prints the
prompt to the provided output and returns a NUL-terminated guest-heap line
like the native terminal import. The embedding program owns the streams.
This import is a terminal transport, not a HolyC command interpreter.
