# How the JVM port runs HolyC

Enter these lines in the [desktop shell](../README.MD#holyc-to-jvm):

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
[STAGE1.HC](../Src/STAGE1.HC) and its includes. The [JVM capture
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
JAR itself still requires the offline seed. The [startup self-test](HCRT_JVM_STARTUP_PROBE.md)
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
4. [ProgramLinker](JVM_PROGRAM_LINKER.md) publishes a typed entry in the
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
  binding work. [HolyC exception handlers](HOLYC_JVM_EXCEPTIONS.md)
  use JVM exception regions rather than restoring a native CPU stack.
- **Tasks.** [GuestScheduler](../runtime/jvm/aiwnios/runtime/GuestScheduler.java)
  manages guest tasks. [GuestMultiCore](../runtime/jvm/aiwnios/runtime/GuestMultiCore.java)
  coordinates workers. The host installs the current task and CPU context
  for guest code. The Swing thread queues input; the guest drains it and
  updates a 640 × 480 indexed framebuffer.
  [Follow a Varoom sound task](JVM_ENVIRONMENT.md#run-and-retire-a-task)
  from an AOT call to the managed worker and back to the shell.
- **Services.** [The environment list](../runtime/jvm/boot/prompt/hcrt_environment.tsv)
  identifies host services and hardware-specific operations. For example,
  `Play` and `Snd` are HolyC; the [speaker](../runtime/jvm/aiwnios/runtime/GuestSpeaker.java)
  implements the underlying tone. HolyC `FileRead` calls into the
  [mounted drive adapter](JVM_HOST_IO.md). It can write the byte count
  to [a local in the live caller](JVM_HOST_IO.md#pass-a-live-local-to-projected-fileread).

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
