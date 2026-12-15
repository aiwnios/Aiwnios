# Export a HolyC function to Java

For the desktop JAR and interactive compiler use [the JVM walkthrough](JVM_PORT.md).
This guide starts with exporting a method for a Java caller.

Use the default native AIR build and its matching boot directory containing `Src/`, `Doc/`,
`God/`, and `HCRT2.BIN` / `HCRT2.DBG.Z`. If needed, create the HCRT files
in a boot directory populated with those source directories:

```sh
(cd /path/to/boot && /path/to/aiwnios -db)
```

With a source file `Sum.HC`:

```c
I64 Sum(I64 n) {
    I64 i, s=0;
    for (i=1; i<=n; i++) s+=i;
    return s;
}
```

export the named function:

```sh
python3 tools/holyc-to-jvm.py /path/to/aiwnios /path/to/boot Sum.HC Sum Slop.class
```

The generated `Slop.class` declares a public static `long Sum(long)`. For
example, save this as `Main.java` and run `javac Main.java && java Main`:

```java
class Main {
    public static void main(String[] args) {
        System.out.println(Slop.Sum(10));
    }
}
```

It prints `55`. The output basename is the default-package Java class name;
the selected HolyC function name is the Java method name. No JDK is needed
to generate the class. Running this scalar result needs neither Aiwnios nor
any AIR Java runtime.

The wrapper compiles trusted HolyC through Aiwnios's self-hosted AOT compiler
in a temporary boot root. It does not execute the source module's top-level
statements, although normal compile-time evaluation still runs. Write a
standalone module with a named function; the wrapper supplies `KernelA.HH`.
The actual CIR-to-AIR lowerer hands its AIR directly to the classfile emitter.
No Java source, textual AIR, or native machine code is used as input to that
emitter. Unimplemented operations report a compilation error.

## Explicit native interop

Pass `--unsafe` to opt into AIR's native memory and registered-call support.
It is never implicit. For example, compiling
`I64 Bump(I64 *p) { *p+=1; return *p; }` with this option exports a Java
method taking the numeric address as a `long`. Java owns the caller's native
buffer:

```java
long addr = air.runtime.NativeMemory.allocate(Long.BYTES);
try {
    air.runtime.NativeMemory.store(addr, 41, Long.BYTES);
    System.out.println(SlopMemory.Bump(addr));
} finally {
    air.runtime.NativeMemory.free(addr);
}
```

Compile [NativeMemory.java](../vendor/air/runtime/java/air/runtime/NativeMemory.java)
into the application's classpath when using native memory or private frame
storage. Actual private local arrays can use this storage, with exception-safe
cleanup; an exported method cannot return or otherwise escape its private
frame address. Invalid caller-supplied addresses can crash or corrupt the JVM.
Use only trusted source and valid addresses.

Native calls require Java 22+ and the optional
[NativeCalls FFM bridge](../vendor/air/docs/jvm-native-calls.md), with explicit
registration of each native symbol and its fixed ABI. A HolyC function
pointer can receive the address of that registered symbol. Java must load
the native library and pass `--enable-native-access=ALL-UNNAMED` for the
classpath example. This does not resolve Aiwnios globals, execute its HCRT on
the JVM, or turn the whole operating environment into a Java library.

## Automatically populate HCRT exports

The default desktop and prompt builds in `tools/build-jvm-image.py` enable
the JVM image sink for the existing native `-db` capture pass. An ordinary
native build has no extra output. The original HolyC `Cmp` processes
`STAGE1.HC` in its normal include and preprocessor order. Each named function
hands its typed CIR to the regular AIR lowerer with the JVM return ABI, then
the native ABI. At the end of the AOT scope the sink checks the final symbol
identity and definition offset, links resolved calls, and emits a class for
each supported dependency closure. It never searches source text or
recompiles snippets to discover calls. Runtime prompt compilation is a
separate JVM-resident frontend; this is not yet a self-hosting JVM bootstrap.

`hcrt-auto.tsv` covers the loaded HCRT inventory, including rejected symbols
and platform services. Only classes matching that inventory, its parameter
defaults and the recorded layouts enter the JAR. Existing checked host and
HCRT adapters take precedence. An emitted class therefore does not imply
a new runtime binding. Use the audit below to count actual bindings. Standalone
tests starting with a native boot directory but no `air-image` stage repeat
one isolated `-db` build and require a byte-identical `HCRT2.BIN`.

`runtime/jvm/boot/prompt/hcrt_environment.tsv` excludes environment
services and hardware operations. A host-provided service still requires an
[explicit compatible Java import](JVM_ENVIRONMENT.md#bind-a-host-service). A closure may need private frames,
shared globals, callbacks or a variadic argument vector. Each requires
a supported binding and a matching ABI. A scoped checked projection
has a narrower contract than a live method. See [the runtime
boundary](JVM_PORT.md#4-cross-the-host-boundary) and the [current
audit](TASKS.md#jvm-verification-snapshot) before relying on an export.

To exercise the initial compile with and without the side output, including
a macro call and an inactive branch in a temporary HCRT source tree:

```sh
python3 tests/backend/jvm/test_hcrt_image.py --native /path/to/aiwnios --jdk /path/to/jdk
```

To check the generated exports against native Aiwnios (same source and boot
image as the export):

```sh
python3 tests/backend/jvm/test_hcrt_exports.py Aiwnios.jar \
  --jdk /path/to/jdk --native /path/to/aiwnios --boot /path/to/boot --automatic
python3 tools/audit-jvm-exports.py Aiwnios.jar --jdk /path/to/jdk
```

The regression also verifies that a scalar argument cast to a pointer cannot
bypass the private-frame exporter. On this x64 checkpoint, build the native
oracle with `AIWN_JVM_HCRT_PROBE=ON`, `AIWN_BOOT_DEBUG=ON` and `AIWN_LTO=ON`;
the non-LTO bootstrap currently fails in native `Misc_Caller`.

## Link trusted desktop modules

During packaging, `DesktopLinks` joins existing desktop AIR methods to their
native source unit, typed ABI, JVM descriptor and a reviewed set of direct
call edges. `hcrt-links.tsv` records the resulting providers and module
digests. An owner digest detects a stale pairing, not unsafe code. This
path trusts the build's own desktop modules. Its effect classification
ignores ordinary AIR frame, memory and numeric intrinsics and does not
prove bounds or transitive effects for arbitrary bytecode. It is separate
from the checked Cmp closure exporter above.

Live callers must use the active task, in-range pixels and owned scroll
storage. Window geometry updates require the existing task lock, while the
higher-level task update takes that lock itself. The document constructor
rolls back partial allocations. Document distance and deletion accept
only tracked, unlocked, empty documents with intact list sentinels. Rich
editing, nonempty lists and foreign documents are not supported here.

This Linux test pins all 12 reviewed name/owner/descriptor/source/effect
rows and fails on unexpected additions. It tests exclusion rules, constructor
rollback and stale aliases, compares a native HCRT run to actual JVM desktop
output, and verifies prompt recovery after invalid inputs. Requires Xvfb.

```sh
python3 tests/backend/jvm/test_desktop_links.py AiwniosGraphics.jar \
  --jdk /path/to/jdk --native /path/to/aiwnios --boot /path/to/boot
```

## Desktop audio

The desktop image runs the original HolyC `Snd`, `Beep`, and `Play` above
a monophonic Java Sound speaker. HolyC owns the score, note timing, and
`music` state; the JVM host supplies the underlying square-wave output and
scheduler wait. It requires a working Java Sound output device for audible
playback. It does not need LWJGL, a native Aiwnios process, or Wasm at runtime.

On Linux, this checks the actual PCM written by the desktop and verifies
that muting a score does not stop the score from advancing. It uses Xvfb
and a private ALSA capture sink and does not play audio on your speakers:

```sh
python3 tests/backend/jvm/test_audio_output.py AiwniosGraphics.jar --jdk /path/to/jdk
```

## Desktop registry and Talons

The interactive desktop shell keeps `RegDft` and `RegWrite` entries in
`$XDG_STATE_HOME/aiwnios-jvm/registry.bin`, or
`~/.local/state/aiwnios-jvm/registry.bin` if no absolute state directory is
configured. The mounted source tree remains read-only. The launcher can
choose an isolated profile with `-Dhcrt.registryFile=/absolute/path/registry.bin`,
or use an in-memory registry with `-Dhcrt.registryFile=`.

From the Aiwnios checkout, run the desktop JAR without arguments
and enter `#include "T:/Demo/Games/Talons.HC";` at the HolyC prompt. Talons
loads and saves its own score through the same guest registry APIs. The
session regression drives a physical Enter restart, exits with Escape, and
checks the formatted score in a separate JVM:

```sh
python3 tests/backend/jvm/test_talons_session.py AiwniosGraphics.jar --jdk /path/to/jdk
```

## Formatted desktop text

Live `Print`, `StrPrint` and `GrPrint` execute their projected HolyC bodies.
The JVM passes the argument count and a temporary array of 64-bit slots
to the guest, including raw floating-point bits. The stock `StrPrintJoin`
handles formatting (including `%b`, `%h300c` and `%*.*f`). The desktop
routes `PutS` to the active terminal; `GrPrint` draws through `GrPutS`.
The host registry also uses guest `StrPrint` for `RegWrite`.

`StrPrint(NULL,...)` returns a guest allocation the caller must free.
For a non-null destination the JVM renders into a temporary allocation,
checks the available space including the NUL, then copies the complete
string or rejects the call without modifying the destination. The guest
formatter grows its own buffer using `MSize`; this does not relax bounds
on application allocations.

The `--grprint` case in `GraphicsShellWindowOracle.java` enters literal
and mixed string/float/integer calls through the desktop, then compares
their PAL8 framebuffer with the native result.

## Regression test

On Linux with a JDK 22+ and native C compiler:

```sh
python3 tests/backend/test_holyc_jvm.py /path/to/aiwnios /path/to/boot
```

The test emits real classes from HolyC, runs them under the JVM verifier, and
checks scalar results, narrow and floating-point returns, stack arrays, raw
memory updates, registered call results, and rejected unsupported exports.

## Several HolyC functions in one class

For example, save this as `Counter.HC`:

```c
I64 Counter = 7 + 35;
I64 Add(I64 x) { Counter += x; return Counter; }
I64 TwiceThrough(I64 x) { Add(x); return Add(x); }
I64 Get() { return Counter; }
```

With a fresh boot built from this checkout:

```sh
python3 tools/holyc-to-jvm.py --module --globals Counter \
    /path/to/aiwnios /path/to/boot Counter.HC Add,TwiceThrough,Get CounterMod.class
```

This emits one class with three public static Java methods. Calling
`CounterMod.Get()` first returns 42; `CounterMod.TwiceThrough(5)` then returns
52, which a later `Get()` sees. The two calls inside `TwiceThrough` invoke
`Add` directly in the same Java class. No runtime JIT, Unsafe, or Java helper
is needed for this module. Each class gets its own private static state.

Use a comma-separated method list and include all local callees. Use
`--globals` to select `I64` or `U64` globals from the same HolyC AOT module.
A declaration with no initializer is zero-initialized. An initializer
recognized by the actual HolyC integer constant evaluator is preserved;
nonconstant initializers and executable top-level statements are rejected
rather than skipped. Global addresses cannot escape, and unresolved native
symbols are not automatically imported into the JVM.

For explicit startup, include the startup functions in the module list and
pass `--initialize First,Second`. AIR emits calls in that order during JVM
class initialization, after the fields receive their declared constant
values. Each initializer takes zero arguments; repeated names run repeatedly
in the listed order. For example:

```holyc
I64 Counter=7;
U0 First() { Counter=Counter*10+1; }
U0 Second() { Counter=Counter*10+2; }
I64 Get() { return Counter; }
```

```sh
python3 tools/holyc-to-jvm.py --module --globals Counter --initialize First,Second \
    /path/to/aiwnios /path/to/boot Startup.HC Get,Second,First Startup.class
```

`Startup.Get()` returns 712 on first use and does not rerun startup on later
calls. A HolyC `U0` module method is a Java `void` method. The separate
single-function export still uses the scalar-return AIR API.

To link a HolyC external function to a Java shim, give its mapping explicitly:

```holyc
extern I64 HostDouble(I64 n);
I64 F(I64 n) { return HostDouble(n)+1; }
```

```sh
python3 tools/holyc-to-jvm.py --module --import 'HostDouble=bridge/Host.twice:(J)J' \
    /path/to/aiwnios /path/to/boot Caller.HC F Caller.class
```

In this example, put the `bridge.Host` class with a `public static long
twice(long n)` method on the JVM class path. AIR emits a direct call to that
method; it never looks up an operating-system symbol or falls back to native
code. Each `--import` maps an actual HolyC `extern` or `import` function,
and cannot replace a local body. The declaration and the Java signature must
agree. Verified examples use `J` for HolyC integer words and `V` for `U0`.
Unmapped calls fail export. Linking a class does not check the Java class path:
the JVM still reports a missing class or Java method at runtime.

## Compile a source string in a running JVM (experimental Linux x64)

The embedded demo runs the **native** Aiwnios loader, its self-hosted HolyC
compiler and AIR through the Java Foreign Function & Memory API. The JVM
loads and executes the resulting class bytes. It does not launch a compiler
subprocess, and it does not run the compiler itself as JVM bytecode.

Build the normal executable and a fresh matching `HCRT2.BIN` in a private
boot directory with `Src`, `Doc` and `God`. Configure a separate CMake
build with `-DAIWN_JVM_EMBED=ON` and build target `aiwnios` to produce
`c/libaiwnios.so`. Use JDK 22 or newer and the same AIR flags as for native
HolyC export:

```sh
javac -d /tmp/embedded-jvm examples/holyc-jvm/embedded/*.java
AIWN_BLOCK_BACKEND=1 AIWN_BLOCK_STRICT=1 AIWN_CIR_LEGACY_OPT=0 \
  AIWN_CIR_TYPED_LOCALS=1 AIWN_CIR_VALUE_ARGS=1 \
  java --enable-native-access=ALL-UNNAMED -Xverify:all -cp /tmp/embedded-jvm Main \
    /path/to/c/libaiwnios.so /path/to/fresh-boot Sum 10 \
    < examples/holyc-jvm/Sum.HC
```

The demo prints its JVM PID and then reads HolyC from stdin. It compiles
`Sum`, defines the returned class and prints `55`. The Java helper also
supports several linked methods and repeated compiles on the original
platform thread. One compiler session is supported per JVM process. The
normal native GUI, debugger signals and scheduler are not started by this
mode. Use it only with trusted source and a trusted, matching boot image:
it is not a sandbox and runs native compiler code inside the JVM process.
The Java `compile` overload's fourth argument explicitly opts into native
memory or Java-provided task context; the default is off.

For an external HolyC global, use `--module --unsafe --data-import`:

```holyc
class Pair { I64 first, second; };
extern Pair HostPair;
I64 GetSecond() { return HostPair.second; }
```

```sh
python3 tools/holyc-to-jvm.py --module --unsafe \
    --data-import 'HostPair=bridge/Host.pairAddress:()J' \
    /path/to/aiwnios /path/to/boot Data.HC GetSecond Data.class
```

The Java `public static long pairAddress()` provider must return the live
base address of the external object. It does not return the value stored at
that address. For a pointer global, return the address of the slot storing
the pointer, not the pointee's address. The generated code preserves the
original member offsets, loads and stores. The host owns the storage layout,
bounds and lifetime. Use this only with trusted source and providers, and
put AIR's `NativeMemory` and `TaskContext` helpers on the class path. No
provider is chosen implicitly, and a mapping cannot replace a local global.

With `--module --unsafe`, actual HolyC string literals use AIR-owned native
storage tied to the generated class. AIR copies the bytes produced by the
HolyC compiler, including embedded zeroes and any terminator. A pointer to a
literal can be read by another HolyC method or passed to an explicit Java
import. Literal addresses are stable for the loaded class. Keep the class
alive for as long as host code keeps any of its raw addresses, and do not
free the addresses yourself. Include AIR's `ModuleBlobs` and `StaticData`
helpers alongside `NativeMemory` and `TaskContext`. This does not enable
arbitrary native static data or inline assembly.

Aiwnios retains each function's AIR and binds its actual compiler symbols
to the selected declarations. AIR owns the module layout, call and field
linkage, classfile generation, and verifier constraints. This is not a JVM
port of the whole Aiwnios compiler or HCRT.

```sh
python3 tests/backend/test_holyc_jvm_module.py /path/to/aiwnios /path/to/boot
python3 tests/backend/test_holyc_jvm_data_imports.py /path/to/aiwnios /path/to/boot
python3 tests/backend/test_holyc_jvm_literals.py /path/to/aiwnios /path/to/boot
```

For a fixed function-pointer call in a module, select its caller explicitly
with `--managed-indirect CALLER[,CALLER...]`. Direct calls still require
ordinary local or import bindings. The marked dynamic calls accept only
registered Java method handles of the exact call signature; they do not
dispatch to a raw native address. Integer, float, and double value carriers
are supported; variadic calls and indirect void signatures are not covered
by this interface. The application must keep its registration live.

Run `tests/backend/jvm/indirect_guest.py --module` with the native compiler,
boot directory and `--jdk /path/to/jdk-27` for the verifier test. It checks
published bytecode for exclusively managed dispatch, rejects the same module
without opt-in, and verifies 8,192 calls across eight task scopes.

Closing the Java helper removes its temporary files. The native compiler
stays loaded until the JVM exits.
For live plain-source tokenization inside the JVM, see [HOLYC_JVM_LEXER.md](HOLYC_JVM_LEXER.md).
