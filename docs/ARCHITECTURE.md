# How Aiwnios runs HolyC

Aiwnios compiles its runtime and its applications from HolyC. The
difference is **when** it compiles them. The build prepares a runtime
image. At the prompt, the running system compiles new definitions and
statements against that image.

## Where the compilers meet

```mermaid
flowchart TD
    C["C seed parser"] --> IR["Typed HolyC IR: CIR"]
    H["HolyC compiler"] --> IR
    IR --> A["CIR to AIR"]
    IR --> CL["Cranelift bridge"]
    A --> N["Native machine code"]
    CL --> N
    A --> W["Wasm64 module"]
    A --> J["JVM classes for the boot image"]
    P["Live HolyC in the JAR"] --> L["CIR to Java AIR records"]
    L --> B["JVM classes in memory"]
```

The initial [C parser](../c/parser.c) gets the compiler running. The
[HolyC code generator](../Src/AIWNIOS_CodeGen.HC) can then hand its
own typed nodes to C through [one call](../c/direct_handoff.c). Both
use the same [CIR layout](../c/cir.h). The frontend knows a class's
field offsets, the size of a pointed-to element and which declaration a
name refers to. A backend need not parse HolyC to recover them.

For example, if `p` points to an `I64`, `p[i]` reads eight bytes at
`p + 8*i`. CIR retains the information needed to scale the index. The
[AIR lowering](../c/backend/block_lower.inc) expresses the calculation
and load as typed operations in a basic block. The target chooses how
to encode the address and the read. The [live JVM lowering](../ports/jvm/runtime/boot/loop/CirLoopLowering.java)
does the corresponding work inside the JAR.

## What each target loads

[The compiler bridge](../c/cl_bridge/runtime.inc) calls `CL_Compile`.
With the default AIR build, [the dispatcher](../c/backend/compile.inc)
takes a view of CIR in execution order and selects an output path.
The [AIR submodule](../vendor/air) implements the target encoders.
Cranelift is an alternative consumer of CIR, not a pass after AIR.

| Target | Prepared ahead of time | On a new definition |
| --- | --- | --- |
| Native | The seed compiles the generated `STAGE1.HC` and its includes to a target-specific `HCRT2.BIN`. | AIR or [Cranelift](../cranelift_backend/src/lib.rs) emits machine code. The runtime publishes a callable entry. |
| WebAssembly | A native build emits a Wasm64 `HCRT2.BIN`. The site also contains the Emscripten runtime and compressed assets. | AIR emits a module. [JavaScript glue](../wasm/runtime_glue.js) instantiates code and connects function table entries. |
| JVM | The native compiler emits JVM classes alongside its normal build. The packager combines these with the compiler and Java host in a JAR. | The resident compiler emits a class from AIR records and links the new method into the session. |

A boot image contains code and data prepared for its target. A native
`HCRT2.BIN` cannot stand in for the Wasm bundle, and the JAR does not
execute the native binary. The same HolyC source can use different
calling conventions on each target.

## Where to make a change

- **An expression means the wrong thing everywhere:** compare
  [parser and type handling](../c/optpass.c) with the HolyC frontend.
  For node layout and the direct handoff, see the [developer manual](../DEVMAN.md).
- **Only one output differs:** compare the CIR operation with its
  [lowering](../c/backend/) and the target's ABI. On the JVM, distinguish
  [image generation from live compilation](../ports/jvm/README.md) first.
- **The calculation is right but input, scheduling or files differ:**
  follow the operation into the [native platform layer](../c/platform/),
  [Wasm host](WASM_ARCHITECTURE.md) or [Java runtime](../ports/jvm/runtime/aiwnios/runtime/).
  Compare the same program in the [test harnesses](BUILD_AND_TEST.md).
