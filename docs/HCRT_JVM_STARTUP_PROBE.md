# Probe real HCRT startup statements on the JVM

This developer test can run the first **3,936 ordered IET_MAIN records** from
the x64 HCRT, with shorter modes for the earlier milestones. It is not
a JVM boot of Aiwnios. Native Aiwnios performs the two
self-hosted HolyC compilations; a separate JVM runs the resulting startup
bytecode without a native Aiwnios library, embedded code pointers, or fallback.

Configure a native Clang Aiwnios build as usual with
`-DAIWN_BACKEND=MIR -DAIWN_SKIP_BOOTSTRAP=ON -DAIWN_JVM_HCRT_PROBE=ON`.
Only the optional probe build contains the capture hook. Run it from this
source tree with JDK 21 or later:

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios
# Optional: run the very same emitted classes through two JDKs
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios \
    --jdk /usr/lib/jvm/java-21-openjdk --jdk /usr/lib/jvm/java-27-openjdk
# Inspect a native x64 layout without rebuilding or invoking Java
python3 tests/backend/jvm/probe.py --inventory /path/to/HCRT2.BIN
```

The driver copies the unmodified HolyC sources into a temporary boot root.
Native `-db` compiles `FULL_PACKAGE.HC`, which calls self-hosted `Cmp` on
`STAGE1.HC` and writes `HCRT2.BIN`. The loader normally resolves symbols in
`LoadPass1` and executes IET_MAIN in patch-table order in `LoadPass2`. These
thunks are anonymous, separate from exported HolyC methods. The first build
identifies the real IET_MAIN offsets and symbol relocation records; the second
captures the corresponding borrowed AIR before native instruction selection.
A run refuses to execute the probe if locations, symbol names or addends do not
match. There is no assumption that total native code bytes are deterministic.

For this scalar-store subset, the resolver supplies the address of a
Java-owned relocation cell as one `long` argument instead of a native
`AIR_DATA_ADDR`. AIR emits the rest of each original function, including
the pointer load, literal, float bit conversion if present, and store.
Java binds each cell to its symbol base plus the original addend. It poisons
the memory first, executes the classfiles under `-Xverify:all`, and checks
every word and both adjacent canaries after **each** initializer.

The first writes initialize `sys_os_version=5.030`, `target_fps=30.0`, and the
nine `cnts` fields from `Src/KGlbls.HC`. Record 12 is an import call:
`SetGs(&cpu_structs[0])` needs addressable CPU storage and per-thread GS.
Record 13, `aiwnios_boot_task=__CAlloc(sizeof CTask)`, needs the bootstrap
task/heap and a genuine zeroing allocator: in this snapshot the arguments
are 3126 and zero (default heap). Simply returning an arbitrary pointer
or skipping the calls would not implement either statement.

On local x64 `02426f7` with typed locals/value arguments and the default
inliner off, the patch table contained 21,769 initializer records, 1,812
named export records (not all functions) and 26,328 relocation sites across
271 distinct symbol names. The Java test checks an ordered functional
prefix, not a percent-complete estimate. Even the managed probe does not
initialize a complete FS/task state, run the scheduler, execute KMain, or
enter the HolyC prompt.

## Optional: the first real host import (JDK 22+)

With a runtime providing AIR's managed-call registry and mutable
`TaskContext`, test **12** ordered startup records instead:

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios --managed \
    --jdk /path/to/jdk-27 --air-runtime /path/to/air
```

This emits record 12's actual AIR call and pointer arithmetic into a class.
The two inputs are Java-owned relocation cells for the allowlisted SetGs
callback and the zeroed 64-element CPU array. For this x64 HCRT, CCPU has
a 272-byte stride. The harness asserts that scoped GS changes to CCPU[0]
exactly once, with FS unchanged; it does not touch native hardware TLS or
call a native Aiwnios function. The original HolyC declaration is U0;
this older scalar AIR represents the indirect call as J:J, so the explicitly
registered Java adapter returns zero. The top-level IET_MAIN return is ignored.

## Optional: allocate the real boot task (JDK 22+)

With the Aiwnios Java `DataHeap` host, test through **14** ordered startup
records:

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios --heap \
    --jdk /path/to/jdk-27
# Build the classes and check the symbol/addend mapping without running them:
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios --capture-heap
```

If the DataHeap development change is in a separate worktree, use
`--heap-source /path/to/DataHeap.java` instead of `--heap`.

The JVM runs record 13's original AIR call to `__CAlloc(3126,0)` against
the allowlisted Java host allocator. The bytecode, not the harness, stores
the returned pointer into `aiwnios_boot_task`. The test checks all 3126 zero
bytes, default-heap ownership in the adjacent `CMemUnused` header, exact
`MSize` and allocation accounting, and unchanged canaries. It verifies
that record 14 independently clears the initially poisoned
`local_time_offset` while the allocated boot task is still live. The harness
then releases the task and checks the heap count returns to zero.

Native MAlloc uses the current Fs heap when the heap argument is null.
The test explicitly installs the corresponding default data heap for the
separate Java bootstrap host; it has not yet ported native task creation
or code heaps. The allocation contract is independently checked against
the native allocator by the DataHeap test.

## Optional: all consecutive date and charset table writes (JDK 22+)

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios --heap --tables \
    --jdk /path/to/jdk-27
```

This continues for another 296 actual AIR startup records, with the boot
task still live: two 12-element U16 date tables and seventeen 16-element
U32 charset bitmaps. The driver reads the literal values independently from
the unmodified HolyC declarations and checks each captured AIR value and
width. It checks IET_MAIN order and each native relocation, then verifies
every table byte and every guard byte after every JVM call. It does not
replace the compiled stores with host writes.

## Optional: static strings and bind Adam as the current task (JDK 22+)

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios --heap --tables --strings \
    --jdk /path/to/jdk-27
```

Record 311 begins the managed static-data phase with
`sys_pos_pows_lets=" KMGTPEZY"`. Its real AIR stores an address into a global,
rather than storing the string inline. The probe preserves the exact
`DK_BYTES` payload, including embedded NULs, high bytes, and trailing NUL.
It resolves the data operand to AIR's Java-owned `StaticData` arena and
the destination to the original global relocation cell. No generated
record uses a native Aiwnios process pointer.

The checks compare all five static payloads to their HolyC source and read
the escaped pointers back from their actual global slots after every later
initializer, with byte canaries. The second charset table pass reuses the
same storage, as it does in the native HCRT. The probe also validates the
later color tables and FAT name layout against the constant definitions and
packed class declarations. The resulting 593 scalar stores and five static
addresses in records 15–612 run with the boot task still live.

Record 613 uses the live boot-task relocation from record 13 and copies
the pointer to `adam_task`. Record 614 uses the existing managed-call
registry to bind the pointer to the current scoped Fs and leaves Gs unchanged.
By default the test stops **before 615, `TaskInit(adam_task,0)`**, a local HolyC call
requiring working heap controls (both data and code), task queues,
hash-table and stack creation. It is not replaced by a stub. This is
a real ordered x64 bytecode startup prefix, not full Aiwnios boot.

## Linkage-only check of record 615

```sh
python3 tests/backend/jvm/taskrecord.py --run /path/to/aiwnios \\
    --jdk /path/to/jdk-27
```

This separate opt-in check uses `AIWN_HCRT_TASK_RECORD=1` under the developer
probe build. The fresh HCRT's actual IET_MAIN thunk is captured at record
615 and its short `TaskInit` call is bound by AIR to the explicit Java
method `aiwnios/runtime/HcrtTaskRuntime.taskInit:(JJ)J`. The two original
loads still read the relocation cell and then the pointed-to `adam_task`
field. Its incoming stack size is the original zero immediate. AIR emits a
Java `run(long)` method with a void return, since the native IET_MAIN loader
also discards the original statement's result.

The isolated test uses a call recorder, not a task runtime. It checks the
direct JVM import and both loads with `javap`, then changes the relocation
cell and task field independently to verify the exact pointer on three
invocations. This check does not execute HolyC TaskInit or extend the
614-record ordered boot result in the default mode.

## Ordered boot through the real TaskInit call

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios \
    --heap --tables --strings --task-init --jdk /path/to/jdk-27
```

Record 615 now calls the original HolyC `TaskInit` (and `Seed`) compiled by
AIR in the same Java process. It receives the exact task allocated in record
13 and assigned to `adam_task` and Fs in records 613–614. `Seed` reads the
same live `cnts` storage initialized in record 3. The host supplies the
initially zero `text` and `blkdev` globals and models the pre-drive display
attribute. Both heap descriptors, 1,046 task/queue/hash state checks, a
262,144-byte stack allocation, and the `/Home` directory are verified.

This is 615 ordered startup records, not full boot. The probe stops before
record 616 (`sys_font_std[0]`). It does not switch onto the guest stack,
provide executable code-heap allocations, or launch a scheduler.

## Indirect guest calls

`tests/backend/jvm/indirect_guest.py` exports a HolyC indirect caller and two
different HolyC targets ahead of time. In a separate JVM with native access
denied, it registers both generated methods and makes 8,192 calls by
function handle across eight simulated task contexts. The targets read the
live Fs or Gs binding, and bogus, stale, and wrong-signature handles reject.
This uses the single-function JVM export. It does not test compiling HolyC
inside the JVM, module-level indirect calls, or the real task scheduler.

## Spawn and schedule a second HolyC task after the ordered boot prefix

```sh
python3 tests/backend/jvm/probe.py --run /path/to/aiwnios \\
    --heap --tables --strings --task-init --second-task \\
    --jdk /path/to/jdk-27
```

The JVM carries out all 615 verified startup records, including the
original HolyC TaskInit for Adam. The optional scheduler probe then allocates
a child CTask from Adam's heap and invokes the unchanged generated HolyC
TaskInit a second time. It checks all 1,046 task-state conditions and that
the child has its own live data heap and stack. The original HolyC
TaskQueInsChild and TaskQueIns place it in Adam's child and run queues,
with the native Spawn outer break-lock ordering.

The Java host selects the child from the actual guest run queue, enters
its Fs and default-heap scope, and runs its generated HolyC entry once.
The entry checks its own Fs, inherited Gs, parent and hash links, argument,
and default-heap allocation. TaskQueRem and the sibling-list splice restore
Adam's queues; the host restores Adam's scope. A separate native process runs
the original `Spawn` and `Yield` with the exact same guest entry and compares
the resulting observations. The JVM side does not call native Aiwnios.
The probe also runs Adam and its child through a nested HolyC function that
calls `Yield`. Each task has its own Java virtual thread. The JVM import
`Yield=aiwnios/runtime/GuestScheduler.yieldTask:()V` suspends that thread
until its next turn, preserving the outer and inner frames. Both use the same
CPU, distinct Fs bindings, and their own data heaps in a shared arena. The
test checks exact interleaving, 16 and 31 yields, per-task locals, an allocated
block held across yields, single entry, and the same final results as native
Aiwnios (818 and 835). A throwing task cancels a suspended peer, which
unwinds before the runner returns.

The same probe also maps the original seven-argument HolyC `Spawn` call
to a Java host import. A running Adam spawns a child, that child spawns its
own child, and all three preserve locals and task state across nested
`Yield` calls. Each spawn runs unchanged HolyC `TaskInit`, `TaskQueInsChild`
and `TaskQueIns`. The two descendant stacks and CTasks are retired in
reverse order after all workers join, preserving live parent pointers.
The probe includes a child surviving its parent's return and a bad target
that cancels a suspended parent without starting unregistered code.

The Java host resolves only explicitly registered JVM entries; general
function-address expressions such as `&GuestEntry` are not yet lowered to
JVM handles. This is a single-CPU scheduler for runnable tasks, not the
full native `Src/Sched.HC` policy. It does not run native MakeContext,
schedule other CPUs, or implement sleep/wakeup, preemption, or pending Break.
The coordinator does not access guest pointers while the workers run.
Without the optional table continuation this run stops before record 616.

The JVM host uses the reusable `aiwnios.runtime.TaskDispatch` adapter for
one cooperative entry call. It rejects an unregistered task before binding
it as Fs, and restores the previous AIR task context and heap after either
a normal return or an exception. Guest HolyC still owns task initialization, queue linking, and unlinking.
The Java scheduler owns active turns and parking.

The separate, opt-in `--live-compiler /path/to/libaiwnios.so /path/to/embedded-boot`
mode compiles fresh trusted HolyC after the 615th startup record in the same
Java process, then runs the new bytecode as the second task and checks that
it sees the child task's Fs. It requires the Linux x64 shared compiler
build from the [embedded compiler instructions](HOLYC_JVM.md). The compiler
itself remains native. The ordinary `--second-task` run does not load it.

## Font and compiler tables on the live boot task

Append `--compiler-tables` to `--heap --tables --strings --task-init`. This
runs records 616–3,169, then the optional `--second-task` scheduler check.
Both fonts contribute 256 original U64 stores. The next 51 initializers
populate 17 packed internal type descriptors, followed by 1,989 initializers
for 221 opcode descriptors (including unaligned eight-byte HolyC Bools and
name pointers). The last two records initialize the lexer zero and the
document-type source mask.

The manifest marks the TaskInit boundary in a single guarded image shared
by all table writes. The post-task continuation executes while Adam's
original Fs, heaps, task pointer and static data still live. The source
declarations independently verify every destination byte and every escaped
string pointer. The emitted thunks execute the original operations, including
signed negation and bit shifts, rather than copying the manifest into memory.

On x64 with JDK 27 the 3,169-record run also matches the native second-task
result. It stops before the original short call to `CmpLoadDefines()` in
record 3,170. That call must install real definitions in Adam's live hash
table using `DefineLstLoad`; it is not another static table write.

## Execute the first compiler initialization calls

Add `--compiler-init` to the `--compiler-tables` run. The original
nullary call thunks after the data tables now invoke the generated HolyC
`CmpLoadDefines`, `CmpFillTables`, and `CMiscInit` while Adam is current, with his data
heap set as the default. `DefineLstLoad`, hashing, and bucket insertion
are unchanged HolyC bodies. Fifteen definition names are looked up in
Adam's live hash table; their string bytes and sub-index contents, and
all 1,180 U32 entries in the four operator/token maps, match native startup.

The explicit Java bootstrap imports provide a bounded copy from registered
static blobs into heap storage, source-location lookup and the unpadded
hex formatting used by `MStrPrint("AD:0x%X",Caller(1))`. The latter
receives a copied Java `long[]`, never a pointer into an expired frame.
The debugger source links resolve to the genuine generating class, method
and bytecode site; these virtual addresses are not native return PCs.
This is not a full portable MStrPrint, native stack unwinder, or HolyC REPL.
Record 3,172 calls the original `CMiscInit`, which reads the same live
packed type table that records 1,128–1,178 wrote. The generated HolyC
`PrsClassNew`, `HashTableNew`, and `CmpAddKw` build and link the actual
compiler hash table. The native oracle compares all 17 class descriptors
and their pointer-depth variants, the raw-type aliases, and all 60 keyword
names/tokens. Atomic bit set on a packed class uses CAS on the naturally
aligned word containing the bit; the base field itself need not be aligned.

The next 764 original scalar stores initialize the compiler static counter,
the five keyboard/scan-code tables and the keyboard mutex. They run in
the same static image, after CMiscInit, with the original task still live.
The probe stops at record 3,937, `SetKBCallback(&KBCb)`. Both the native
relocations and live AIR confirm that call edge. Boot needs an actual
managed keyboard callback, not a discarded registration.

## Run the captured boot without Aiwnios's native library

Add `--bundle /path/to/AiwniosBoot.jar` to the validated
`--compiler-init` run above. You can also add `--second-task` to capture
the scheduler regression. Do not select `--live-compiler` for this image.

```sh
java --illegal-native-access=deny -Xverify:all -jar AiwniosBoot.jar
```

The archive is verified again in an empty directory with no native
compiler on PATH before it is published. It contains the captured Java
classes, the Java runtime support, and data manifests. The native
toolchain still builds those classes offline, but running the archive
needs only the JDK used to build it. This is the verified boot prefix,
not an interactive image or a native-free live HolyC compiler.

## Original keyboard callback and guest FIFOs

Add `--keyboard` to the `--compiler-init` run. The original #3,937
`SetKBCallback(&KBCb)` thunk retains its relocation load and indirect AIR
call. The service cell contains a managed registration import; the callback
argument carries a managed function handle to the original HolyC `KBCb`.
The next original record zeros `ms_mtx` on the same live image.

For the input fixture only, after record 3,938, the original HolyC `KbdInit`
allocates both real FIFOs. A short input burst invokes the registered
guest callback, is drained using the real `FifoI64Rem`, and is decoded
using the live startup tables and `ScanCode2Char`. Twelve press/release
events and final queue/key/mutex values match native. Before the guest
queues are ready, dispatch refuses events rather than bypassing them.

A `--keyboard --bundle /path/to/boot.jar` archive can accept one line of
up to 128 printable ASCII characters from standard input with no native
compiler or library:

```sh
printf 'Aa Z 019 !\n' | java --illegal-native-access=deny -Xverify:all \
    -Dhcrt.keyboard.stdin=true -jar /path/to/boot.jar
```

This checks real headless host input through the ingress FIFO, not the
later task message pump or a HolyC shell. `KbdInit` normally runs inside
`KMain`; the fixture does not increment the ordered boot count for it.
Record 3,939 is still pending: `SetMSCallback(&HMSSet4)` needs an original
guest mouse handler and its managed input/state.

## Original mouse callback with native SDL event rules

Add `--mouse` to the `--keyboard` run. Record 3,939 registers the original
generated HolyC `HMSSet4` through the same managed function-handle contract.
The next four records initialize the profiler's pointer, CPU, buffer
cursor and active flag. The JVM stops before record 3,944, the first
entry of x86-only opcode metadata in this x64-derived image.

The Java host implements the SDL `MSCallback` contract in
`c/windows.c`: left/right button bits, inverted cumulative wheel values,
viewport clamping and scaling to 640×480, and relative motion from the
center. The offline oracle compiles and executes the original C callback
with the same eight event structures, then feeds its arguments into the
original native HolyC handler. All 32 translated values and 136 checked
guest state values match JVM. The JVM handler uses a Java full fence and
spin hint instead of native inline assembly. The real `MsInit2` and `MsInit` run for the isolated input
fixture; neither is counted as part of the ordered prefix.

### Running the original KMain

Add `--kmain` to the ordered probe to run the original HolyC `KMain` body as
AIR-emitted JVM bytecode after the 3,943 proven records. It uses the same Adam
task and boot globals, plus a Java `GuestEnvironment`. The current directory
is mounted as read-only virtual drive `T:`; no physical drives or unrelated
host paths are opened. The native oracle compares 20 results: the input pump, the indirect
font-toggle callback and its directly linked inverse, the keyboard hooks, both
fonts, task and screen dimensions, virtual drive state, the power-table
endpoints, and published system definitions.

```sh
python3 tests/backend/jvm/probe.py --run /path/to/offline/aiwnios \
    --jdk /path/to/jdk \
    --heap --tables --strings --task-init --compiler-tables --compiler-init \
    --keyboard --mouse --kmain --bundle /path/to/AiwniosKMain.jar
java --illegal-native-access=deny -Xverify:all -jar /path/to/AiwniosKMain.jar
```

The offline tool still uses native Aiwnios to emit classfiles and check parity.
The resulting archive requires only Java. The ordered-prefix count does not
include `KMain` or later x64-specific startup records. Guest message routing,
the registry operation and the native guest desktop remain outside this
bootstrap.

Add `--prompt` to the build command to include the [live HolyC command
compiler](HOLYC_JVM_PROMPT.md). Pass `--prompt` to the resulting archive to
enter the original `UserTaskCont` / `CmdLinePmt` / `ExeCmdLine` after `KMain`.
For example:

```sh
printf '21*2+9;\n' |
    java --illegal-native-access=deny -Xverify:all -jar AiwniosKMain.jar --prompt
# boot-prompt 51
```

It accepts successive commands from stdin until EOF. Without the archive's
`--prompt` argument, startup runs without reading stdin.

The JVM prompt also imports record layout metadata from the native compiler's
real hash table at image-build time. The archive stores names, field offsets,
sizes, array dimensions and base-class references, never process addresses.
Fresh JVM compiler contexts rebuild those records via the original
`PrsClassNew` and `MemberAdd`. The differential oracle compares all visible
named members of `CTask`, `CDC` and `CDoc` against the native source of truth.
Native function bodies and callback prototypes are not imported by this step.

### Launching the desktop terminal

Add `--terminal` alongside `--prompt` when building the archive. Run the
archive with `--desktop`. Click **Terminal** or press **Ctrl+Alt+T** while the
guest window is focused, then type a HolyC expression ending with a semicolon.
For example, `62*3-50;` displays `136`, while `1.0/4.0;` displays `0.25`. The prompt stays
open for the next command, including after a compile error. **Ctrl+D** ends the
terminal session; close the window to stop Aiwnios.

The button posts the same physical scancode as the keyboard shortcut.
The original `KBCb` and `CheckForKBData` invoke the guest's `CtrlAltT`
handler. The Java terminal service creates a child with the real
`TaskInit`, links it into the guest task queues and uses the managed
scheduler. The input stream only accepts reads while the child is both
the current task and the guest's focused task. On exit, the service
restores Adam's focus and reaps the child. This is a continuous terminal in
the Java window; it does not boot the original graphical environment, and
its command support is bounded by the current JVM compiler profile.

The headless test posts real scancodes for two good commands around one
invalid command, then sends Ctrl+D. The child computes 51 and 85, reports
one compiler error, and processes exactly 20 typed bytes. The test also
posts a key before launch to demonstrate that Adam's input is not delivered
to the child. Test the graphical path on an isolated X server:

```sh
javac -cp AiwniosJvmDesktop.jar -d /tmp/desktop-oracle \
    tests/backend/jvm/DesktopTerminalOracle.java
xvfb-run -a java --illegal-native-access=deny -Xverify:all \
    -cp /tmp/desktop-oracle:AiwniosJvmDesktop.jar DesktopTerminalOracle
```

### Original HolyC graphics frame checkpoint

Add `--graphics` to the `--kmain` build, without `--prompt` or `--terminal`.
This mode runs the single-CPU path of the original `InitCPUs`, then
`GrInit1`, `GrInit2`, `GrSetUpTables`, and the original `GrUpdateScrn` as
AIR-emitted JVM bytecode. The Java host provides the display surface and
palette sink; it does not draw the guest glyphs, borders or framebuffer.

The frame fixture configures matching window geometry through the original
`WinHorz`/`WinVert` and `WinZBufUpdate` code, and draws a sample through the
original text layer. Both native and JVM paths join the `KBCb` keyboard FIFO
with `CheckForKBData` and the original Ctrl+Alt+F font callback. The test
compares identical SHA-256 digests for two distinct complete 640×480 PAL8
frames and verifies that the Java RGB surface presented every pixel with
its guest palette. Native Aiwnios contributes only the offline compiler
and differential oracle; the standalone JAR reruns both frames with native
access denied.

The probe also launches a separate managed `Window Mgr` task using the
original `TaskInit` and guest task queues. It runs the startup body used by
`WinMgrTask` and the same frame routine used by `WinMgrSleep`, checks that
the child owns the drawing state and presents the same original frame,
then reaps it. The bounded headless run does not enter the desktop event
loop. The live view runs the original outer `WinMgrTaskLoop`. Its sample
has the original editor pulldown menu but no DolDoc display, so it
does not execute editor command handlers, document layout, or closing a
guest task from its window border. Multicore, screen recording and nonempty
ODE services are also unbound. The fixture reports unbound services rather
than substituting a Java implementation for guest graphics.

Use `java --illegal-native-access=deny -Xverify:all -jar AiwniosGraphics.jar
--guest-desktop` to open a plain Java framebuffer view of the scheduled HolyC
window manager's sample. The scheduled guest runs the persistent manager
loop, redraws and yields through `WinMgrSleep`, and collects keyboard and
pointer input through the original `KbdMsgsQue` and `WinQueIPMsgs` paths. The original guest `TaskMsg` delivers
both to the focused Adam task. Press Ctrl+Alt+F to see the original guest
font change; close the window to reap the manager. There is no Java
terminal toolbar in this view.

The optional `GraphicsWindowOracle.java` runs under Xvfb, sends physical
keyboard and pointer events via AWT Robot, and verifies both original
key-down/up and pointer-movement jobs in the focused task. It also checks
that the visible Swing surface transitions between the exact RGB checksums
of the independently generated native frames. On systems where the default
EGL tries a physical GPU under Xvfb, use Mesa software rendering and disable
Xvfb's GLX extension.

The boot image builds the six actual pulldowns from `Doc/EdPullDown.DD`
using the native build-time `MenuFile` parser; the original Java-bytecode
guest `DrawMenu` and `WinKeyNavMenu` read live `CMenu` entries at
runtime. The probe compares all 307,200 menu pixels for File > Save with
the original native renderer. The Robot oracle additionally opens File with
Alt, selects Save with Down, and checks delivery of its original paired
Ctrl+S jobs to the focused guest. It does not write a file or use any
Java-native menu widgets.

The probe additionally posts a paired message using the normal guest
`TaskMsg` path and consumes it with `ScanMsg` and `JobsHndlr`. It verifies
that the queue returns to its empty sentinel and that the caller's break
lock is unchanged. Call jobs and dynamic compilation from the permanent
graphical job loop are not exercised by this message checkpoint.

### Plain DolDoc edit and save checkpoint

Add `--doldoc` to the graphics probe. The generated HolyC
creates a document, supplies key input through the original DocPutKey
and EdCharIns in the middle of an existing text tag, and handles Ctrl+S
through the original DocSave/DocWrite. The save replaces a longer text
file on a fresh temporary Java-mounted drive.
The native oracle writes the same document. The test compares complete
file bytes including tabs, newlines and literal dollar signs. The
standalone JAR reruns this headless checkpoint with native access denied.

Use `java --illegal-native-access=deny -Xverify:all -jar AiwniosDolDoc.jar
--guest-desktop-doldoc` to see the same plaintext document in the actual
guest window. The original guest scheduler, keyboard queue, and window
manager deliver typed text and the File > Save menu action to the same
document. Actual HolyC recalculation paints the guest glyphs. The
temporary J: document is removed when the window closes; the mode is a
boot checkpoint, not a persistent editor for host files.

The separate `GraphicsDocumentWindowOracle.java` Robotic Xvfb test
clicks to position the original guest caret, types and uses Backspace,
verifies the changed guest pixels, then saves through physical Alt+Down. Its complete saved file matches the native
oracle for that edit. Full DocRecalc is too big for one JVM method; the
image emits its original entry switch and finalization separately, using
one bounded context per calculation. A separate native/JVM data oracle
also checks the original foreground, cursor-movement, tab, and newline
geometry. The live editor still accepts only its bound plaintext mode:
rich document parsing, full editor commands and other layout modes
remain outside this checkpoint.

### Open a formatted DolDoc in the live JVM window

Use an image built with `--graphics --doldoc --welcome`. To open the original
bundled welcome screen or select a local standalone file:

```sh
java --illegal-native-access=deny -Xverify:all -jar Aiwnios.jar --guest-desktop-start
java --illegal-native-access=deny -Xverify:all -jar Aiwnios.jar --guest-desktop-open "./Doc/CompilerOverview.DD"
```

The JVM snapshots only the selected regular `.DD` file (1–65,536 bytes),
without mounting its directory. The guest sees one private read-only file and
an empty boot drive. HolyC `DocRead`, `DocLoad`, `DocPutS`, `PrsDollarCmd` and
the generated HolyC lexer parse the bytes. The original guest window manager
and DolDoc layout render the resulting text, colors, alignment and link labels.
Links are inert and Ctrl+S cannot write to the source file.

The viewer covers static text markup, not a general file picker or rich editor.
Numeric markup arguments must be bounded integer or character literals.
Binary attachments, compressed `.DD.Z` files, code and callbacks, live
forms, sprites and audio are outside the viewer's supported format. It reports
unsupported markup instead of executing it. The separate plaintext editor
remains available with `--guest-desktop-doldoc`.

Use an X11 display or Xvfb for the live differential oracle:

```sh
xvfb-run -a -s '-screen 0 1024x768x24 -extension GLX +extension XTEST' \
  python3 tests/backend/jvm/doldoc_file_probe.py --native ./build-native/aiwnios \
  --jdk "$JAVA_HOME" --jar ./Aiwnios.jar
```

The fixture is the unmodified repository `Doc/CompilerOverview.DD`: the
native and JVM results agree on all 25 document entries, six links and
307,136 RGB pixels. The single 8×8 tile occupied by the live mouse pointer
is excluded. The oracle also clicks a link and sends Ctrl+S, checks that
the file and its neighbors are unchanged, rejects invalid media, and
reopens the bundled welcome screen.


### Load source from the guest prompt

A standalone desktop or terminal image can submit `#include "T:/path/file.HC";`
through the original HolyC prompt. It reads the uncompressed source bytes only
through the mounted read-only drive. Nested relative paths resolve from the
including file first; the original lexer owns the include and macro frames.
The JVM limits each command to 64 source reads, 4 MiB of included bytes, and
32 nested include/macro frames. This does not load DolDoc binary attachments
or compressed sources. The original source NUL remains the end-of-text marker.

The managed prompt supports persistent, zero-initialized primitive arrays with
one fixed extent (1–256 elements), including grouped declarations and narrow
integer/F64 element reads and writes across commands. Array initializers and
multiple dimensions are not yet bound. The original HolyC parser supplies the
dimension and lvalue CIR, and the managed task data heap owns the storage.

The prompt also accepts `U0` functions. Bare return produces zero on the
managed word ABI, and implicit fallthrough preserves a final integer
expression, as on native. Floating results on `U0` fallthrough are rejected.

Named record pointer arguments retain their individual class and pointer depth
when a managed prompt function is called from a later command. The compiler
rebuilds simple user-defined record layouts from their actual HolyC members
and offsets instead of borrowing pointers into the previous compiler context.
The differential test uses two record types with distinct field offsets and
calls the first function from a second later-compiled function against the
same backing data. User-record inheritance, function-pointer fields and
multiple array dimensions are not yet serialized by the prompt.

The unchanged stock `Demo/Games/Collision.HC` now publishes all four of its
64-element state arrays and recognizes the `U0` return type on the first
drawing-function declaration. It stops at the `CTask *` argument on line
15 because live kernel record type bindings are not yet imported into the
prompt's compiler. Collision is not yet a playable JVM game.
The native workload oracle separately runs the original game to actual moving
pixels and Escape. Source inclusion and fixed-size arrays are independently
checked against native.

### The managed graphics-call boundary

The live prompt can bind registered, typed JVM routines as HolyC symbols
without native lookup. The standalone prompt compares the original HolyC
`SqrI64` and managed `Sqrt` against native, including calls from new HolyC
functions. The graphical image also binds the original `GrCircle` when the
kernel type image is present. The original HolyC `Circle` routine calls its
managed `GrLinePlot` callback and retains the original clipping and pixel
operations. The native/JVM oracle compares every palette byte of a 64×64
offscreen raster with two arcs; circle brushes are explicitly unbound.


The same prompt supports the packed subword views declared by the real
`KernelA.HH` integer unions. A typed access such as `values[i].i32[1]`
therefore uses the original union layout and the normal compiler memory
operations. The native oracle compares signed/unsigned reads, cross-width
updates to an addressable array element, and a frame-local array view.


A statement call keeps its effect but discards a return value with no CIR
consumer. The test verifies a side-effecting call inside a loop, and a
nested call whose return is actually consumed as the third argument.

With the kernel type image loaded, the `Fs` and `Gs` bindings return the
current JVM carrier's actual HolyC task/CPU addresses, with the original
`CTask *` and `CCPU *` types. The prompt does not substitute a synthetic
task. The graphical shell's real `Fs->addr==Fs` reads back its own task
through the managed pointer return and original record metadata.


A mounted source file can exceed the interactive 512-token command budget.
The compiler uses a bounded source-driven budget, capped at 32,768 tokens
per command. The lexer stops text at the original NUL; binary tail bytes
do not expand the limit. The statement nesting limit is 128 and budget
violations recover to the same prompt instead of killing its guest task.
