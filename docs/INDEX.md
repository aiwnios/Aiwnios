# Aiwnios documentation

Start with the [build and first command](../README.MD#holyc-to-jvm) or
[follow HolyC through the compiler](ARCHITECTURE.md).

## Build, run and change the compiler

- [Builds and tests](BUILD_AND_TEST.md): Bazel, CMake, native, Wasm and JVM.
- [Developer manual](../DEVMAN.md): CIR layout, calling conventions and adding an opcode.
- [WebAssembly](WASM_ARCHITECTURE.md): runtime linking, workers and task stacks.
- [Roadmap and verification snapshots](TASKS.md): known gaps and historical results.

## JVM

| Question | Guide |
| --- | --- |
| What runs at build time, at the prompt and inside HotSpot? | [Trace a HolyC call](JVM_PORT.md) |
| How can Java call a HolyC function without the desktop? | [Class and module export](HOLYC_JVM.md) |
| How does a command become a method? | [Live compiler](HOLYC_JVM_LIVE_COMPILER.md), [lexer](HOLYC_JVM_LEXER.md), [expressions](HOLYC_JVM_EXPRESSIONS.md), [CIR folding](HOLYC_JVM_CIR_FOLD.md) |
| What persists between commands? | [Prompt](HOLYC_JVM_PROMPT.md), [definitions](HOLYC_JVM_PROMPT_DEFINITIONS.md), [program linker](JVM_PROGRAM_LINKER.md) |
| Which services does Java supply? | [Environment](JVM_ENVIRONMENT.md), [host I/O](JVM_HOST_IO.md), [video and input](JVM_VIDEO_HOST.md) |
| How can I reproduce a specific bootstrap or runtime check? | [Startup](HCRT_JVM_STARTUP_PROBE.md), [TaskInit](HCRT_JVM_TASKINIT.md), [heap fixtures](JVM_DATA_HEAP.md), [exceptions](HOLYC_JVM_EXCEPTIONS.md) |

The focused guides describe particular fixtures and development stages.
For the desktop's current behavior and limitations use the
[JVM walkthrough](JVM_PORT.md) and [verification snapshot](TASKS.md#jvm-verification-snapshot).

## Performance notes

[Cranelift](CRANELIFT_PERFORMANCE.md), [Wasm SIMD](WASM_SIMD_PERFORMANCE.md),
[Wasm JIT](WASM_JIT_PERFORMANCE.md) and [browser workloads](WASM_PERFORMANCE.md)
record measurements for the builds named there. Results for the retired
MIR backend are not measurements of AIR.
