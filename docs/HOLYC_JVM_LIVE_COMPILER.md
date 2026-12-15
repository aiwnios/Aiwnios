# Compile fresh HolyC in a running JVM

This trusted-source profile accepts a source file containing signed-word
HolyC functions with up to 16 parameters: signed words, F64, single-level data
pointers or pointers to a source-defined record. It runs the
original HolyC declarator, variable, statement, and expression parsers;
maintains and validates the real CIR arena; lowers supported CIR into AIR;
and lets AIR emit a class, which the JVM then verifies and defines.

[NumberTools.HC](../examples/holyc-jvm/live/NumberTools.HC) is a runnable
module using Euclid's algorithm, local initialization, direct calls,
recursion, arithmetic, `if`, `while`, `for`, `break`, and standalone
increment/compound-assignment statements. No native compiler library,
subprocess, JNI, FFM compiler bridge, or precompiled input program runs in
the JVM. The compiler bootstrap classes are prepared ahead of time; they
still use AIR's trusted Unsafe guest memory.

Run the differential probe with JDK 24+ and a native host/HCRT build
carrying the compact JVM exporter and packed-import support:

```sh
python3 tests/backend/jvm/loop/probe.py /path/to/aiwnios /path/to/boot \
    --jdk "$JAVA_HOME" --air-runtime /path/to/air --output /tmp/holyc-live-compiler
printf '%s\n' "$PWD/examples/holyc-jvm/live/NumberTools.HC" |
    "$JAVA_HOME/bin/java" -Xverify:all --illegal-native-access=deny \
    -cp /tmp/holyc-live-compiler aiwnios.runtime.LoopHost --stdin
```

The JVM signals readiness before test source files are created and delivered.
The isolated runtime compares 189 invocations over 21 functions with the
offline native compiler oracle and checks errors for a missing return,
incorrect arity, potentially uninitialized locals, and embedded NULs.

Java callers can use `LoopHost.compile(sourceBytes)`; the resulting module
exposes named exports and their arities, JVM class bytes, and exact
invocation by name. No guest compilation heap stays open during calls.

[ArrayTools.HC](../examples/holyc-jvm/live/ArrayTools.HC) compiles directly
from fresh source, too. It mutates an indexed word, sums a caller-owned array
and updates a byte. Pointer arithmetic/element scaling comes from the original
HolyC frontend. To invoke pointer-taking functions, enter the caller's
`DataHeap` scope and pass a live allocated payload address or interior
pointer. Each generated memory access checks its full width; null,
out-of-allocation, and overrun addresses are rejected. The compiler does not
reinterpret a Java number as arbitrary process memory. Scalar-only functions
still need no heap during execution.

[RecordTools.HC](../examples/holyc-jvm/live/RecordTools.HC) declares a
packed nine-byte `class` (an unsigned byte and an unaligned word) and a
`union` whose fields overlap. The original HolyC `PrsClass`, `PrsVarLst`
and `PrsMembers` determine sizes and offsets. The native/JVM comparison
mutates three records through both `h->field` and `rows[i].field`, and
checks the union by writing a byte and reading back the overlaid word.

## Managed late linking

Publication happens after code emission and successful JVM class definition: the JVM resolves the generated Java methods, registers them
as opaque managed call handles, and only then exposes those handles. No
handle is a data address. The managed task oracle compiles on one real
cooperative task, yields, invokes the new module using registered handles
from its peer task, resumes with the previous `Fs`, `Gs`, and heap state,
and verifies that closing the link revokes the handles.

The JVM path uses managed CIR-to-AIR lowering, class definition, and
AIR’s managed-call registry. It needs no native compiler bridge or
executable guest addresses.

### Calling a different live module

Declare an `extern` prototype in the caller's HolyC, as in
[ImportedScore.HC](../examples/holyc-jvm/live/ImportedScore.HC). Bind it
when compiling, either directly to a Java/HolyC function or to a
`ProgramLinker.Publication` import slot:

```java
var provider = LoopHost.compile(providerSource);  // defines I64 Weight(I64,I64)
var caller = LoopHost.compile(callerSource, Map.of("Weight", provider.exportHandle("Weight")));
long result = caller.invoke("Score", 7);
```

All declared imports must be bound, and the JVM signature must match
exactly (I64 maps to Java long, F64 to double). An import is not re-exported.
Bindings belong to the generated hidden class, so two compilations of an
identical caller can use different providers. To support provider unloading
and later replacement, bind `publication.wordImport("Weight")` instead.
In this form each invocation checks the live namespace; an unbound slot fails
rather than calling stale code. Neither binding strategy resolves native
symbols. The standalone CLI supplies no imports.

### Typed floating point

[FloatTools.HC](../examples/holyc-jvm/live/FloatTools.HC) uses original
HolyC F64 declarations, floating-point literals, arithmetic, conversions
and comparisons. The JVM descriptor of `WeightedAverage(I64 n,F64 f,I64 bias)`
is `(JDJ)D`; arguments, locals, results, and calls stay typed as Java
`double`. Use `module.exportHandle("WeightedAverage")` for exact
`MethodHandle.invokeExact`, or `module.invokeTyped("WeightedAverage", 7L, 0.25, 4L)`.
The CLI parses arguments using the exported signature.

The native AIR differential covers unordered NaN comparisons, zero/nonzero
branches, signed zero, direct mixed-type calls, an exact typed imported call,
and F64-to-I64 conversion for NaN, infinities and finite values. Tested
conversions truncate toward zero, saturate on overflow, and yield zero for
NaN.

[FloatMemory.HC](../examples/holyc-jvm/live/FloatMemory.HC) reads and writes
F64 through allocated guest buffers, packed record fields, and fixed local
arrays. AIR emits typed double loads and stores; width checks are shared
with integer memory, including unaligned fields. The differential checks
11 raw results, including the sign of zero and a noncanonical NaN payload.
Native AIR/MIR in the reference build faults on direct indexing of
F64 array declarators; the differential uses explicitly typed pointer
aliases for native execution, and a separate JVM assertion exercises
direct source indexing of both local arrays and array fields.

Casts that reinterpret raw bits, modulo, advanced operators and full
source semantics are not yet in this profile.

### Narrow integers and Bool

[NarrowTools.HC](../examples/holyc-jvm/live/NarrowTools.HC) and
[NarrowCasts.HC](../examples/holyc-jvm/live/NarrowCasts.HC) cover signed and
unsigned 8-, 16-, and 32-bit arguments, locals, pointers, and fixed arrays.
Storage truncates to the declared width. Loads extend with the declared
signedness, while arithmetic operates on the full word. Integer Java
descriptors remain `long`. This matches the native reference, including its
word-valued return carrier for narrow declarations. In Aiwnios's
`KernelA.HH`, `Bool` is a `U64` alias, so it remains eight bytes and is
not coerced to 0 or 1.

Integer lvalue casts reinterpret storage, whereas integer temporary casts
change the value's type metadata without narrowing its word. Narrower views
of live virtual locals model little-endian storage; widening into adjacent
native-frame data is not supported. The native oracle compares 49 results
including unaligned loads, overflow, partial writes, signed/unsigned
comparison and shift, and F64-to-unsigned conversion. F64 bit reinterpretation
remains outside this module profile.

## Limits

This is not the full `Cmp`/prompt entry point of a booted HCRT. The bounded
profile doesn't yet cover general types, pointer-to-pointer, by-value aggregates,
data/FFI imports, undeclared forward calls, preprocessing,
exceptions, switch, or complete compiler semantics. The native C `air_lower_full` is not executed in the JVM;
the signed-word adapter matches a tested subset. Original HolyC sources
and the native compilation path are unchanged.

## Use a standalone compiler JAR

After running the differential probe with `--output /tmp/holyc-classes`,
package those classes with:

```sh
python3 tests/backend/jvm/loop/package_cli.py --jdk "$JAVA_HOME" \
    --runtime /tmp/holyc-classes --output /tmp/AiwniosJvmCompiler.jar
java -Xverify:all --illegal-native-access=deny -jar /tmp/AiwniosJvmCompiler.jar \
    --list examples/holyc-jvm/live/NumberTools.HC
java -Xverify:all --illegal-native-access=deny -jar /tmp/AiwniosJvmCompiler.jar \
    --run examples/holyc-jvm/live/NumberTools.HC Gcd 48 18
```

The packager verifies a separate, freshly written two-function program,
negative arguments, and rejection of incorrect call arity before exposing
the JAR. The runtime package requires JDK 24+ and trusted HolyC source.

The [Java runtime linker](JVM_PROGRAM_LINKER.md) is shared by the live compiler
and the ordered HCRT SetFs relocation.

The frontend supplies the field offsets, element types and strides of
packed records. The record oracle also checks indexed unaligned stores,
byte truncation and trailing offsets. For fixed arrays the parser allows
up to eight dimensions, 65,536 elements per axis and 2²⁴ elements total.
Guest storage limits still apply. The [live terminal](HOLYC_JVM_PROMPT_DEFINITIONS.md)
also tests address-taking, array layouts and persistent definitions.

## Inspect the boot image's HolyC exports

At image-build time the native kernel walks the active hash tables, keeping
one visible `HTT_FUN` per name. The image's `hcrt-functions.tsv` contains
class names, pointer depths, raw type tags, argument flags and default
availability, never code addresses. A declaration is not a callable binding.
In particular, a startup method may require an active driver, a private
memory layout or a callback that the interactive prompt cannot supply.

For the desktop image built by `tools/build-jvm-image.py`, run:

```sh
python3 tools/audit-jvm-exports.py build/AiwniosGraphics.jar --jdk "$JDK" \
    --require Mat4x4IdentEqu --require D3Unit --output build/hcrt-bindings.tsv
python3 tests/backend/jvm/test_hcrt_exports.py build/AiwniosGraphics.jar \
    --jdk "$JDK" --native "$AIWNIOS" --boot "$BOOT"
```

The first command launches an isolated, native-access-denied JVM and compares
the prompt's successfully inserted functions to the bundled ABI. It separately
lists same-named AIR methods, including ones **not** bound. The report checks
method carriers and default positions; it does not prove behavior for every
possible input. `--strict` fails if any non-private symbol is missing, including
platform-only entries. The second command compares matrix, vector, allocation,
scalar, memory, queue and bit operations against native `ExePutS2`. It checks
overlap in both directions for `MemCpy`, signed byte differences for `MemCmp`,
and the old bit as well as the modified storage for bit updates. The native
prompt discards the result of a bare bit intrinsic, so those checks consume
its result in an expression. `BOOT` is
the matching native boot directory with `Src`, `Doc`, `God`, `HCRT2.BIN` and
`HCRT2.DBG.Z`. Only the differential oracle needs this directory.

The JVM sprite renderer currently accepts bitmap, point, line, polyline,
rectangle, mesh and their color, thick, shift and transform operations. It validates the
complete sprite before drawing. The native/JVM graphics oracle draws the
two original Talons claw bitmap attachments and compares the full PAL8
surface. Curved, text, flood-fill and other sprite operations are
not covered by the `Sprite3`/`Sprite3B` bindings yet.
