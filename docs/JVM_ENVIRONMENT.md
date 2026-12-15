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

The [JVM boot image](HCRT_JVM_STARTUP_PROBE.md) invokes the original
`KMain` and can launch a focused HolyC terminal task from its Java window.
The [interactive profile](HOLYC_JVM_PROMPT.md) handles successive signed-word
commands and recovers from parser errors. It is not the original full
graphical environment; the [live module compiler](HOLYC_JVM_LIVE_COMPILER.md)
has a separate set of supported types and imports.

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
