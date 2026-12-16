# Aiwnios documentation

Start with the [build and first command](../README.MD#holyc-to-jvm) or
[follow HolyC through the compiler](ARCHITECTURE.md).

## Build, run and change the compiler

- [Builds and tests](BUILD_AND_TEST.md): Bazel, CMake, native, Wasm and JVM.
- [Developer manual](../DEVMAN.md): CIR layout, calling conventions and adding an opcode.
- [WebAssembly](WASM_ARCHITECTURE.md): runtime linking, workers and task stacks.
- [Elbrus e2k](E2K_PORT.md): native preflight, guest ABI, scheduling and validation gates.
- [Elbrus E8C2 v5 pipeline optimizations](E2K_PIPELINE_OPTIMIZATIONS.md): RR allocation, `%g18..%g31` spill tier, 6-wide FP, multi-pass VLIW scheduler, if-conversion and `SS.ipd` control.
- [Roadmap and verification snapshots](TASKS.md): known gaps and historical results.

## JVM

[HolyC on the JVM](JVM_PORT.md) is the consolidated guide: offline image,
live compilation, symbols, exceptions, host services and standalone
export. [Build and test the desktop](BUILD_AND_TEST.md#jvm-desktop) or
read the [dated verification results](TASKS.md#jvm-verification-snapshot).

## Performance notes

[Cranelift](CRANELIFT_PERFORMANCE.md), [Wasm SIMD](WASM_SIMD_PERFORMANCE.md),
[Wasm JIT](WASM_JIT_PERFORMANCE.md) and [browser workloads](WASM_PERFORMANCE.md)
record measurements for the builds named there. Results for the retired
MIR backend are not measurements of AIR.
