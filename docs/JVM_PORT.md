# HolyC on the JVM

This is the reference for the desktop, live compiler, and standalone
class export. For commands to build the JAR, configure its drives, and
run integration tests, see [Builds and tests](BUILD_AND_TEST.md#jvm-desktop).

## Trace one call

Enter these lines in the desktop shell:

```c
I64 SquarePlus(I64 n) { return SqrI64(n)+2; }
SquarePlus(7);
```

The result is `51`. The build compiled `SqrI64` ahead of time (AOT),
before the JAR existed. The prompt compiled `SquarePlus` on demand,
after startup. A third compiler, HotSpot's just-in-time compiler (JIT),
may eventually turn either method into machine code.

```mermaid
flowchart TD
    S["HolyC runtime and compiler sources"] --> N["Native seed: typed CIR to AIR"]
    N --> C["Class files and symbol metadata"]
    C --> J["JAR: guest classes and Java host"]
    J --> P["Running HolyC prompt"]
    X["SquarePlus definition"] --> P
    P --> L["Live CIR to AIR records"]
    L --> B["AirWordClass emits class bytes"]
    B --> D["Define class and link methods"]
    J --> D
    D --> R["SquarePlus calls SqrI64"]
```

## 1. Build the image once

The [build script](../tools/build-jvm-image.py) uses a native x86-64
Aiwnios executable as a seed. During `-db`, the HolyC compiler processes
the generated `STAGE1.HC` and its includes. The [JVM capture
path](../c/backend/block_lower.inc) gets the typed compiler IR (CIR)
while the original declarations, layouts and function identities are
available. It lowers the function for the JVM separately from native
code generation. It does not translate x86 instructions back into HolyC.

The [image writer](../c/backend/jvm_image.inc) and [kernel
writer](../c/backend/jvm_kernel_image.inc) use AIR's C class writer.
[Packaging](../tools/jvm/auto_hcrt.py) uses typed dependencies and
manifests to decide which entries can be bound. Some compiler and
desktop classes still have explicit build recipes. A class in the JAR
is evidence of emission, not proof the shell can call all its methods.

For example, [KMath.HC](../Src/KMath.HC) defines `SqrI64` as `i*i`.
The [lexer recipe](../tools/jvm/lexer.py) includes the original function
in `HolyCLex`. Inspect the result after the [Bazel build](BUILD_AND_TEST.md#jvm-desktop):

```sh
jar=bazel-bin/runtime/jvm/AiwniosGraphics.jar
javap -p -classpath "$jar" -c -s HolyCLex | grep -A13 -m1 'long SqrI64'
```

```text
descriptor: (J)J
...
4: lload_2       // push i from a local
5: lload_2       // push i a second time
6: lmul          // replace both operands with their product
7: lstore 4
9: lload  4
11: lreturn
```

`(J)J` means one Java `long` in and one `long` out. The instructions are
the compiled HolyC body. [PromptHost](../runtime/jvm/boot/prompt/PromptHost.java)
registers a handle to the method under the HolyC name. Registering the
name in Java did not implement multiplication in Java.

## 2. Start the guest

[HcrtImageMain](../runtime/jvm/boot/HcrtImageMain.java) selects the
startup mode. [The boot sequence](../runtime/jvm/boot/HcrtStaticStartup.java)
runs the supported prefix of HCRT initialization in source order. A table
or task created by one statement may be used by the next. The desktop
then connects the [display and input](../runtime/jvm/boot/HcrtGraphics.java)
to a live shell.

The JAR contains the compiler needed to run new commands. Rebuilding the
JAR itself still requires the offline seed. The [startup self-test](BUILD_AND_TEST.md#jvm-desktop)
checks an ordered prefix, not full self-hosting or every desktop operation.

## 3. Compile a definition in the session

1. The resident HolyC lexer and parser process `SquarePlus`. The compiler
   knows that `n` is an `I64` and that `SqrI64` takes one argument.
   [PromptHost.compileBody](../runtime/jvm/boot/prompt/PromptHost.java)
   starts lowering the definition.
2. [CirLoopLowering](../runtime/jvm/boot/loop/CirLoopLowering.java)
   turns CIR into blocks of typed AIR operations. A call records its
   target and argument values. A later addition uses the call result.
3. [LoopHost](../runtime/jvm/boot/loop/LoopHost.java) passes the records
   to `AirWordClass.emitModule` from the [pinned AIR](BUILD_AND_TEST.md#air-submodule).
   The [JDK Class-File API](https://openjdk.org/jeps/484) produces bytes
   in memory. Self-contained classes can use `defineClass`. A class
   needing bound imports can use `defineHiddenClassWithClassData` and
   call an exact `MethodHandle` from its class data.
4. [ProgramLinker](#symbols-and-session-lifetime) publishes a typed entry in the
   current environment. Here `publishCode` describes the method as `J:J`
   (one word in, one out) and returns a token for the published entry.
   The next command resolves `SquarePlus`, passes
   `7`, receives `49` from the prebuilt method and adds `2`. Including
   a [game](../Demo/Games/Collision.HC) feeds a longer source file through
   the same live compiler. Neither path launches `javac`, Wasm or a native
   compiler subprocess.

The [JVM verifier](https://docs.oracle.com/javase/specs/jvms/se24/html/jvms-5.html#jvms-5.4)
checks bytecode types and compatible stack states at branches. A
[method's code array](https://docs.oracle.com/javase/specs/jvms/se24/html/jvms-4.html#jvms-4.7.3)
can contain at most 65,535 bytes. A class can contain many such methods.
Valid bytecode need not run as optimized machine code:
[HotSpot](https://docs.oracle.com/en/java/javase/24/vm/java-hotspot-virtual-machine-performance-enhancements.html)
decides separately what to compile as it observes execution.

## 4. Cross the host boundary

A HolyC integer, data pointer and callback token can all have descriptor
`J`. Their meanings come from the compiler and runtime, not the descriptor.

- **Data.** Tasks share one guest address space. Heaps track allocation
  lifetime, not separate kernel and user address spaces. The image
  records symbols and relocations so AOT and live code can refer to the
  same mutable cell. Reusing the address does not cache its value.
  [Live code](../runtime/jvm/boot/loop/LiveDataMemory.java) and
  [projected image methods](../runtime/jvm/boot/prompt/BoundedLinks.java)
  use different access paths. Do not assume every load checks allocation
  ownership. JVM verification does not sandbox guest pointers.
- **Calls.** A managed callback token identifies a typed callable in
  the session. A synchronous callback may borrow arguments for the
  duration of its call. A variadic entry receives the HolyC tail as a count and a vector of
  words, not Java `Object...`. Only signatures supported by the selected
  binding work. [HolyC exception handlers](#exceptions)
  use JVM exception regions rather than restoring a native CPU stack.
- **Tasks.** [GuestScheduler](../runtime/jvm/aiwnios/runtime/GuestScheduler.java)
  manages guest tasks. [GuestMultiCore](../runtime/jvm/aiwnios/runtime/GuestMultiCore.java)
  coordinates workers. The host installs the current task and CPU context
  for guest code. The Swing thread queues input; the guest drains it and
  updates a 640 × 480 indexed framebuffer.
  [Follow a Varoom sound task](#run-and-retire-a-task)
  from an AOT call to the managed worker and back to the shell.
- **Services.** [The environment list](../runtime/jvm/boot/prompt/hcrt_environment.tsv)
  identifies host services and hardware-specific operations. For example,
  `Play` and `Snd` are HolyC; the [speaker](../runtime/jvm/aiwnios/runtime/GuestSpeaker.java)
  implements the underlying tone. HolyC `FileRead` calls into the
  [mounted drive adapter](#host-io-and-display). It can write the byte count
  to [a local in the live caller](#pass-a-live-local-to-projected-fileread).

## Check the result without a window

From the checkout root, with JDK 24+ on `PATH`:

```sh
jar=bazel-bin/runtime/jvm/AiwniosGraphics.jar
out=$(mktemp -d)
javac --release 24 -cp "$jar" -d "$out" tests/backend/jvm/prompt/PromptOracle.java
printf '%s\n' 'SqrI64(7)+2;' 'I64 SquarePlus(I64 n){return SqrI64(n)+2;}' 'SquarePlus(7);' |
  java -Xverify:all --illegal-native-access=deny -cp "$out:$jar" aiwnios.runtime.PromptOracle --session
# session 2 0 51
```

The [oracle](../tests/backend/jvm/prompt/PromptOracle.java) runs two
expressions in one session. The last result is `51`. For broader evidence,
compare the [export audit, regression suites and GUI harness](BUILD_AND_TEST.md#jvm-desktop)
with the [recorded results and failures](TASKS.md#jvm-verification-snapshot).

## Symbols and session lifetime

[ProgramLinker](../runtime/jvm/aiwnios/runtime/ProgramLinker.java)
publishes case-sensitive names and exact Java method handles (word,
float and double carriers). The guest sees an opaque callable token,
not a native PC. A duplicate is rejected unless the caller explicitly
requests shadowing. New lookups can see a shadow definition; already
bound imports keep the target they acquired. Pending imports link when
a compatible export appears. Retirement revokes callable tokens before
returning; a call that already acquired its target can finish. Lookup
and publication are locked, guest execution is not.

Scalar definitions survive across prompt commands and compiler-error
recovery. Committed signatures can be restored in a fresh compiler
context without reparsing the original source. Global storage belongs
to the session. A declaration's name is published only once compilation
and initialization succeed. See the [prompt host](../runtime/jvm/boot/prompt/PromptHost.java)
for the current supported definition shapes and storage limits.

A [queued call](../runtime/jvm/aiwnios/runtime/GuestJobs.java) holds a
one-shot ticket for the publication and target task. The scheduler checks
the original callable token when a worker starts. Borrowed frame storage
cannot cross tasks; a queued payload needs a live, separately owned
allocation.

## Exceptions

The real HolyC parser recognizes `try` and `catch`. For both live and
offline JVM generation, AIR emits exception-table ranges for the
protected blocks and catches only `GuestExceptions.Thrown`. Inner
ranges take priority. A catch resumes with the same locals, and
`PutExcept` and `EndCatch` retain the guest acknowledgement and rethrow
semantics. A return expression executes outside the current function's
protected range, as on native HolyC.

A real guest's exception code and acknowledgement belong to its task;
standalone calls can use thread-local state. An unrelated JVM failure
does not become a HolyC exception. Direct calls to native
`AIWNIOS_SetJmp` and `AIWNIOS_LongJmp` cannot save or restore a raw JVM
frame. This is structured guest exception support, not native unwinding.

## Host services

The [environment manifest](../runtime/jvm/boot/prompt/hcrt_environment.tsv)
distinguishes JVM services from ordinary HolyC bodies and unsupported
hardware operations. The packager rejects projected definitions for
reserved names. A host slot is bound by its exact signature at runtime;
the manifest alone does not implement it.

### Run and retire a task

When an in-game collision calls stock [`Noise`](../Src/ASnd.HC), its
HolyC body allocates the envelope and calls `Spawn`. The latter resolves
against the session's scheduler bindings, as do `Sleep`, `SleepUntil`
and `Exit`. A projected call is routed the same way as a live call.

1. [HcrtDynamicSpawn](../runtime/jvm/boot/HcrtDynamicSpawn.java) accepts
   a typed `U0` entry with one word argument, checks the payload where
   applicable, and initializes a guest `CTask`.
2. [GuestScheduler](../runtime/jvm/aiwnios/runtime/GuestScheduler.java)
   runs the worker in its task, CPU and drive context. Nested tasks are
   owned by their session; sleeping parks the worker.
3. On teardown, the runtime invokes `Fs->task_end_cb` with that context
   still active and releases the speaker claim. Stock HolyC releases
   the envelope. Waiting teardown stops the parent before reaping
   descendants and retires application tasks before their code.

This path does not prove every native scheduler operation or callback
shape. The one-word `Spawn` route does not cover zero-argument
`CurSongTask`; the no-argument task-end hook is a separate call.

### Host I/O and display

[GuestHostIO](../runtime/jvm/aiwnios/runtime/GuestHostIO.java) provides
virtual drives, console and clocks; HolyC provides the wrappers.
Drives have explicit roots and current directories are task-local.
Read-only source and writable data mounts are distinct. Paths do not
traverse above a root and symlinks are rejected; the mount owner must be
trusted. Java does not emulate a physical disk or RedSea. The display is
640 × 480 with an indexed guest palette. Swing queues keyboard and mouse
events, which the guest drains outside UI callbacks.

### Pass a live local to projected FileRead

Stock [`FileRead`](../Src/DskFile.HC) calls the drive adapter, then
writes the byte count through its output pointer. If the caller passes
`&n` from a live AIR frame, [BoundedLinks](../runtime/jvm/boot/prompt/BoundedLinks.java)
accepts access only for a matching session, thread, and frame extent.
The transactional projection path is heap-only. A synchronous host
import may borrow a frame argument for the call if its import descriptor
explicitly allows that argument; it must not retain or return the address.

## Export a class without the desktop

These are separate entry points, not extra launch modes for the desktop:

| Task | Entry point |
| --- | --- |
| Export `Sum`, then call it from Java | [Single-function example](../examples/holyc-jvm/README.md) |
| Export several methods with shared globals and ordered initializers | [Module example](../examples/holyc-jvm/module/README.md) and [export CLI](../tools/holyc-to-jvm.py) |
| Embed the native compiler in a running JVM | [Experimental embedding example](../examples/holyc-jvm/embedded/) |
| Exercise the self-hosted lexer, expression lowering and live module compiler | [Live probes](../examples/holyc-jvm/live/) and [JVM tests](../tests/backend/jvm/) |

Plain standalone classes use ordinary JVM descriptors. Optional host
imports must name a compatible static Java method. The `--unsafe`
profile can access native storage; the caller owns the allocation and
must keep it live. It is not a sandbox and should not be used for
untrusted input. Neither profile needs the desktop to invoke methods.

## Tests and recorded limits

The [test guide](BUILD_AND_TEST.md#verify-each-layer) separates ordered
startup, export inventory, linkage tests, and the GUI workload suite.
Game smoke tests exercise startup/input/rendering and return to shell,
not completion of every game. Export counts are snapshot evidence,
not a statement that every function or host primitive works. Use the
[verification snapshot](TASKS.md#jvm-verification-snapshot) for dated
results.

The previous [focused documentation set](https://github.com/sneedcat/Aiwnios/tree/cac8ce6802809736b43fb5324d4828f665ec6ff1/docs)
preserves commands and observations for intermediate bootstrap probes.
Do not take those checkpoints as the current port's limits.
